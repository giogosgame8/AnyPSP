// The ready-made player for PSMF videos (libpsmfplayer.prx).
#include "libs/prx/guest_call.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceAtrac/atrac_codec.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "libs/prx/sceMpeg/video_output.hpp"
#include "media/decoders.hpp"
#include "media/mpeg_stream.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <deque>
#include <memory>
#include <optional>
#include <vector>

namespace anypsp::prx {
namespace {

constexpr uint32_t kBadState = 0x80616001u, kUnsupported = 0x80616003u, kBufferTooSmall = 0x80616005u;
constexpr uint32_t kBadStream = 0x80616006u, kBadParameter = 0x80616008u, kNoDataYet = 0x8061600Cu;
constexpr uint32_t kAlreadyExists = 0x80618005u, kCannotOpen = 0x800200D2u;
constexpr uint32_t kBadPointer = 0x80000103u, kBadAlignment = 0x80000023u, kBadWidth = 0x800001FEu;

constexpr uint32_t kMinBuffer = 0x285800u, kMinTempBuffer = 0x10000u, kAudioBytes = 8192;
constexpr uint32_t kHeaderSize = 2048, kPacketSize = 2048, kReadPackets = 32;
constexpr int64_t kPictureTime = 3003, kSoundTime = 4180; // 1/90000 s: 1/29.97 s, and 2048 samples

// Each picture is shown for two updates, which programs do once per vblank.
constexpr uint32_t kUpdatesPerPicture = 2, kUpdatesPerSlowPicture = 6, kUpdatesBeforeStart = 5;

enum class Status : uint32_t { Created = 1, Ready = 2, Playing = 4, Finished = 0x200 };
enum PlayMode : uint32_t { kPlay = 0, kSlowMotion = 1, kStep = 2, kPause = 3, kForward = 4, kRewind = 5 };

struct Player {
    uint32_t handle = 0; // address of the program's buffer
    uint32_t data() const { return handle + 0x100; }
    uint32_t buffer_size = 0;
    int32_t priority = 0;
    Status status = Status::Created;
    bool loop = false;
    uint32_t pixel_format = 3;

    uint32_t file = 0;
    uint32_t file_start = 0; // of the packets
    media::PsmfInfo info;
    uint32_t packets_read = 0;

    uint32_t play_mode = kPlay;
    int32_t speed = 1;
    int32_t video_stream = -1, audio_stream = -1; // among those of their type
    media::StreamId video_id, audio_id;

    std::unique_ptr<media::PacketStream> packets;
    std::unique_ptr<media::AvcDecoder> decoder;
    std::deque<media::Picture> pictures;
    std::optional<media::Picture> picture; // the current one
    bool video_done = false;
    int64_t picture_time = 0;
    uint32_t updates = 0; // since the current picture
    bool step_once = false;
    bool finish_soon = false;
    uint32_t shown_in = 0; // where the current picture was last written
    int32_t shown_width = 0;

    std::unique_ptr<AtracCodec> atrac;
    int64_t audio_time = -1; // of the last sound given out
    bool audio_done = false;
};

std::unique_ptr<Player> g_player; // the PSP allows only one

constexpr uint64_t kShortWait = 200, kDecodeWait = 1000;

void finish(CpuContext* ctx, uint32_t result, uint64_t microseconds = kShortWait) {
    if (guest_runtime_active() && guest_wait_error() == 0u) guest_delay_us(ctx, microseconds);
    ctx->r[2] = result;
}

/// The player that $a0 points to. Sets the result when there is none or it is not in one of `states`.
Player* find_player(CpuContext* ctx, std::initializer_list<Status> states = {}) {
    ctx->r[2] = kBadState;
    if (!guest_range_valid(ctx->mem, ctx->r[4], 4) || !g_player || ctx->mem->read_u32(ctx->r[4]) != g_player->handle) {
        return nullptr;
    }
    if (states.size() != 0 && std::find(states.begin(), states.end(), g_player->status) == states.end()) return nullptr;
    return g_player.get();
}

// ---- The file

/// Calls a function of the file library with other registers left alone.
uint32_t call_io(CpuContext* ctx, uint32_t nid, std::initializer_list<uint32_t> args) {
    const auto saved = ctx->r;
    const uint32_t result = call_export(ctx, "IoFileMgrForUser", nid, args);
    ctx->r = saved;
    return result;
}
constexpr uint32_t kIoOpen = 0x109F50BCu, kIoClose = 0x810C4BC3u, kIoRead = 0x6A638D83u, kIoLseek32 = 0x68963324u;

void close_file(CpuContext* ctx, Player& player) {
    if (player.file) call_io(ctx, kIoClose, {player.file});
    player.file = 0;
}

/// Reads more packets. Returns false at the end.
bool read_packets(CpuContext* ctx, Player& player) {
    const uint32_t total = player.info.stream_size / kPacketSize;
    const uint32_t wanted = std::min(kReadPackets, total - std::min(total, player.packets_read));
    if (wanted == 0) return false;
    const uint32_t bytes = call_io(ctx, kIoRead, {player.file, player.data(), wanted * kPacketSize});
    const uint32_t count = static_cast<int32_t>(bytes) > 0 ? bytes / kPacketSize : 0;
    for (uint32_t i = 0; i < count; ++i) {
        player.packets->add_packet({ctx->mem->host_ptr(player.data() + i * kPacketSize, kPacketSize), kPacketSize});
    }
    player.packets->take_used_packets();
    player.packets_read = count == wanted ? player.packets_read + count : total;
    return count > 0;
}
std::optional<media::AccessUnit> next_unit(CpuContext* ctx, Player& player, media::StreamId id) {
    for (;;) {
        if (auto unit = player.packets->next(id)) return unit;
        if (!read_packets(ctx, player)) return std::nullopt;
    }
}

/// Decodes until there is a picture or the video ends.
bool prepare_picture(CpuContext* ctx, Player& player) {
    while (player.pictures.empty() && !player.video_done) {
        if (const auto unit = next_unit(ctx, player, player.video_id)) {
            player.decoder->decode(unit->data, player.pictures);
        } else {
            player.decoder->finish(player.pictures);
            player.video_done = true;
        }
    }
    return !player.pictures.empty();
}

void restart(CpuContext* ctx, Player& player, uint32_t first_packet, int64_t time) {
    player.packets = std::make_unique<media::PacketStream>();
    player.packets->add_stream(player.video_id);
    if (player.audio_stream >= 0) player.packets->add_stream(player.audio_id);
    player.decoder = std::make_unique<media::AvcDecoder>();
    player.pictures.clear();
    player.picture.reset();
    player.video_done = player.audio_done = false;
    player.picture_time = time;
    player.updates = 0;
    player.step_once = player.finish_soon = false;
    player.shown_in = 0;
    player.atrac.reset();
    player.audio_time = -1;
    player.packets_read = first_packet;
    call_io(ctx, kIoLseek32, {player.file, player.file_start + first_packet * kPacketSize, 0});
}

// ---- Creating a player and choosing a video

void scePsmfPlayerCreate(CpuContext* ctx) {
    const uint32_t out = ctx->r[4], data = ctx->r[5];
    if (!guest_range_valid(ctx->mem, out, 4) || !guest_range_valid(ctx->mem, data, 12)) {
        ctx->r[2] = kBadPointer;
        return;
    }
    if (g_player) {
        finish(ctx, kAlreadyExists);
        return;
    }
    const uint32_t buffer = ctx->mem->read_u32(data), size = ctx->mem->read_u32(data + 4);
    const auto priority = static_cast<int32_t>(ctx->mem->read_u32(data + 8));
    ctx->mem->write_u32(out, 0);
    ctx->r[2] = kBadPointer;
    if (!guest_range_valid(ctx->mem, buffer, 0x100 + kReadPackets * kPacketSize)) return;
    ctx->r[2] = kBadParameter;
    if (priority < 0x10 || priority > 0x6D) return;
    ctx->r[2] = kBufferTooSmall;
    if (size < kMinBuffer) return;
    g_player = std::make_unique<Player>();
    g_player->handle = buffer;
    g_player->buffer_size = size;
    g_player->priority = priority;
    ctx->mem->write_u32(buffer, buffer + 4); // the player's object begins with a pointer to another
    ctx->mem->write_u32(buffer + 4, 0);
    ctx->mem->write_u32(out, buffer);
    finish(ctx, 0, kDecodeWait);
}
void scePsmfPlayerDelete(CpuContext* ctx) {
    Player* const player = find_player(ctx);
    if (!player) return;
    close_file(ctx, *player);
    g_player.reset();
    ctx->mem->write_u32(ctx->r[4], 0);
    finish(ctx, 0, kDecodeWait);
}
void scePsmfPlayerSetTempBuf(CpuContext* ctx) {
    if (!find_player(ctx, {Status::Created})) return;
    ctx->r[2] = ctx->r[6] < kMinTempBuffer ? kBadParameter : 0;
}

void set_psmf(CpuContext* ctx, uint32_t offset) {
    Player* const player = find_player(ctx, {Status::Created});
    if (!player) return;
    const uint32_t name = ctx->r[5];
    if (name == 0) {
        ctx->r[2] = kBadParameter;
        return;
    }
    constexpr uint32_t kReadOnly = 1;
    const uint32_t file = call_io(ctx, kIoOpen, {name, kReadOnly, 0});
    if (static_cast<int32_t>(file) < 0) {
        finish(ctx, kCannotOpen);
        return;
    }
    player->file = file;
    std::optional<media::PsmfInfo> info;
    if (call_io(ctx, kIoLseek32, {file, offset, 0}) == offset &&
        call_io(ctx, kIoRead, {file, player->data(), kHeaderSize}) == kHeaderSize) {
        info = media::read_psmf_header({ctx->mem->host_ptr(player->data(), kHeaderSize), kHeaderSize});
    }
    if (!info || info->stream_offset == 0 || info->streams.empty()) {
        close_file(ctx, *player);
        finish(ctx, kCannotOpen);
        return;
    }
    player->info = std::move(*info);
    player->file_start = offset + player->info.stream_offset;
    player->video_stream = player->audio_stream = -1;
    player->status = Status::Ready;
    finish(ctx, 0, kDecodeWait);
}
void scePsmfPlayerSetPsmf(CpuContext* ctx) { set_psmf(ctx, 0); }
void scePsmfPlayerSetPsmfOffset(CpuContext* ctx) { set_psmf(ctx, ctx->r[6]); }

void scePsmfPlayerReleasePsmf(CpuContext* ctx) {
    Player* const player = find_player(ctx, {Status::Ready, Status::Playing, Status::Finished});
    if (!player) return;
    close_file(ctx, *player);
    player->status = Status::Created;
    finish(ctx, 0);
}

uint32_t count_streams(const Player& player, uint32_t type) {
    return static_cast<uint32_t>(std::count_if(player.info.streams.begin(), player.info.streams.end(),
                                               [&](const auto& stream) { return stream.type == type; }));
}
const media::PsmfInfo::Stream& get_stream(const Player& player, uint32_t type, uint32_t number) {
    const auto& streams = player.info.streams;
    return *std::find_if(streams.begin(), streams.end(),
                         [&](const auto& stream) { return stream.type == type && number-- == 0; });
}
int64_t last_picture_time(const Player& player) {
    return std::max<int64_t>(0, static_cast<int64_t>(player.info.end_time) - player.info.start_time - kPictureTime);
}

void scePsmfPlayerGetPsmfInfo(CpuContext* ctx) {
    const Player* const player = find_player(ctx, {Status::Ready, Status::Playing, Status::Finished});
    if (!player) return;
    const uint32_t out = ctx->r[5];
    ctx->r[2] = kBadPointer;
    if (!guest_range_valid(ctx->mem, out, 20)) return;
    ctx->mem->write_u32(out, static_cast<uint32_t>(last_picture_time(*player)));
    ctx->mem->write_u32(out + 4, count_streams(*player, 0));
    ctx->mem->write_u32(out + 8, count_streams(*player, 1));
    ctx->mem->write_u32(out + 12, count_streams(*player, 2));
    ctx->mem->write_u32(out + 16, 1);
    ctx->r[2] = 0;
}

void scePsmfPlayerConfigPlayer(CpuContext* ctx) {
    Player* const player = find_player(ctx);
    if (!player) return;
    const uint32_t key = ctx->r[5], value = ctx->r[6];
    constexpr uint32_t kLoop = 0, kPixelFormat = 1, kDefault = 0xFFFFFFFFu;
    ctx->r[2] = kBadParameter;
    if (key == kLoop) {
        if (value > 1) return;
        player->loop = value == 0;
    } else if (key == kPixelFormat) {
        if (value > 3 && value != kDefault) return;
        player->pixel_format = value == kDefault ? 3 : value;
    } else {
        ctx->r[2] = kBadStream;
        return;
    }
    ctx->r[2] = 0;
}

// ---- Playing

void scePsmfPlayerStart(CpuContext* ctx) {
    Player* const player = find_player(ctx, {Status::Ready, Status::Playing, Status::Finished});
    if (!player) return;
    const uint32_t data = ctx->r[5];
    const auto time = static_cast<int32_t>(ctx->r[6]);
    ctx->r[2] = kBadPointer;
    if (!guest_range_valid(ctx->mem, data, 24)) return;
    const auto argument = [&](uint32_t index) { return ctx->mem->read_u32(data + index * 4); };
    const uint32_t video_codec = argument(0), video_number = argument(1), audio_codec = argument(2);
    const uint32_t audio_number = argument(3), mode = argument(4), speed = argument(5);
    const uint32_t videos = count_streams(*player, 0), sounds = count_streams(*player, 1);
    if (mode > kPause || time < 0) {
        finish(ctx, kBadParameter);
        return;
    }
    if ((videos != 0 && video_codec != 0 && video_codec != 0x0E) ||
        (sounds != 0 && audio_codec != 1 && audio_codec != 0x0F)) {
        finish(ctx, kUnsupported);
        return;
    }
    if (video_number >= videos || (sounds != 0 && audio_number >= sounds)) {
        finish(ctx, kBadStream);
        return;
    }
    // Playing can only begin where the video's header has an entry point.
    const auto& stream = get_stream(*player, 0, video_number);
    uint32_t packet = 0;
    int64_t begin = 0;
    if (time != 0) {
        const int64_t wanted = static_cast<int64_t>(player->info.start_time) + time;
        const media::EntryPoint* entry = nullptr;
        for (const auto& point : stream.entry_points) {
            if (point.time <= wanted) entry = &point;
        }
        if (!entry || time > last_picture_time(*player)) {
            finish(ctx, kBadParameter);
            return;
        }
        packet = entry->packet;
        begin = std::max<int64_t>(0, static_cast<int64_t>(entry->time) - player->info.start_time);
    }
    player->video_stream = static_cast<int32_t>(video_number);
    player->video_id = stream.id;
    player->audio_stream = sounds != 0 ? static_cast<int32_t>(audio_number) : -1;
    if (sounds != 0) player->audio_id = get_stream(*player, 1, audio_number).id;
    player->play_mode = mode;
    player->speed = static_cast<int32_t>(speed);
    restart(ctx, *player, packet, begin);
    player->status = Status::Playing;
    finish(ctx, 0, kDecodeWait);
}

void scePsmfPlayerStop(CpuContext* ctx) {
    Player* const player = find_player(ctx, {Status::Playing, Status::Finished});
    if (!player) return;
    player->status = Status::Ready;
    finish(ctx, 0);
}
void scePsmfPlayerBreak(CpuContext* ctx) {
    if (find_player(ctx)) ctx->r[2] = 0;
}

void end_video(CpuContext* ctx, Player& player) {
    player.finish_soon = false;
    if (player.loop) restart(ctx, player, 0, 0);
    else player.status = Status::Finished;
}

void scePsmfPlayerUpdate(CpuContext* ctx) {
    Player* const player = find_player(ctx, {Status::Playing, Status::Finished});
    if (!player) return;
    ctx->r[2] = 0;
    if (player->status != Status::Playing) return;
    ++player->updates;
    const bool before_start = !player->picture && player->updates < kUpdatesBeforeStart;
    if (before_start || player->updates < kUpdatesPerPicture || prepare_picture(ctx, *player)) {
        ctx->r[2] = 0;
        return;
    }
    // The player's own thread notices the end; one that is less important than the caller does so later.
    if (guest_runtime_active() && player->priority >= current_thread_priority()) player->finish_soon = true;
    else end_video(ctx, *player);
    ctx->r[2] = 0;
}

void scePsmfPlayerGetVideoData(CpuContext* ctx) {
    Player* const player = find_player(ctx, {Status::Playing, Status::Finished});
    if (!player) return;
    const uint32_t data = ctx->r[5];
    if (!player->picture && player->updates < kUpdatesBeforeStart) {
        ctx->r[2] = kNoDataYet;
        return;
    }
    if (!guest_range_valid(ctx->mem, data, 12)) {
        ctx->r[2] = kBadPointer;
        return;
    }
    const uint32_t target = ctx->mem->read_u32(data + 4);
    const auto width = static_cast<int32_t>(ctx->mem->read_u32(data));

    const bool started = player->picture.has_value();
    bool advance = !started;
    if (started && player->status == Status::Playing) {
        const bool holding = player->play_mode == kStep || player->play_mode == kPause;
        const uint32_t needed = player->play_mode == kSlowMotion ? kUpdatesPerSlowPicture : kUpdatesPerPicture;
        advance = player->updates >= needed && (!holding || player->step_once);
    }
    // Once the program takes the sound, the pictures stay close to it.
    int64_t steps = 1;
    if (advance && started && player->audio_time >= 0 && !player->audio_done && player->play_mode == kPlay) {
        constexpr int64_t kMaxDistance = 5;
        const int64_t distance = (player->picture_time - player->audio_time) / kPictureTime;
        if (distance > kMaxDistance) advance = false;
        else if (distance < -kMaxDistance) steps = 2;
    }
    for (int64_t i = 0; advance && i < steps && prepare_picture(ctx, *player); ++i) {
        if (player->picture) player->picture_time += kPictureTime;
        player->picture = std::move(player->pictures.front());
        player->pictures.pop_front();
        player->updates = 0;
        player->step_once = false;
        player->shown_in = 0;
    }
    if (!player->picture) {
        ctx->r[2] = kNoDataYet;
        return;
    }
    if (width < 0) {
        ctx->r[2] = kBadAlignment;
        return;
    }
    if (width != 0 && width < player->picture->width) {
        ctx->r[2] = kBadWidth;
        return;
    }
    const uint32_t stride = width == 0 ? 512u : static_cast<uint32_t>(width) & ~1u;
    if (player->shown_in != target || player->shown_width != width || player->status == Status::Finished) {
        const PictureArea all{0, 0, player->picture->width, player->picture->height};
        if (!write_picture(*ctx->mem, target, stride, player->pixel_format, *player->picture, all)) {
            ctx->r[2] = kBadPointer;
            return;
        }
        player->shown_in = target;
        player->shown_width = width;
    }
    ctx->mem->write_u32(data + 8, static_cast<uint32_t>(player->picture_time));
    if (player->finish_soon) end_video(ctx, *player);
    finish(ctx, 0, kDecodeWait);
}

void scePsmfPlayerGetAudioData(CpuContext* ctx) {
    Player* const player = find_player(ctx, {Status::Playing, Status::Finished});
    if (!player) return;
    const uint32_t out = ctx->r[5];
    ctx->r[2] = kNoDataYet;
    if (player->audio_stream < 0 || player->audio_done || player->status != Status::Playing ||
        player->play_mode != kPlay) {
        return;
    }
    if (!guest_range_valid(ctx->mem, out, kAudioBytes)) {
        ctx->r[2] = kBadPointer;
        return;
    }
    const auto unit = next_unit(ctx, *player, player->audio_id);
    if (!unit) {
        player->audio_done = true;
        return;
    }
    constexpr uint32_t kHeader = 8;
    const auto& data = unit->data;
    const uint32_t frame_bytes = static_cast<uint32_t>(data.size()) - kHeader;
    const int channels = (data[2] >> 2) & 7;
    if (!player->atrac || player->atrac->frame_bytes() != frame_bytes) {
        player->atrac = AtracCodec::create(true, channels, frame_bytes, false);
    }
    std::vector<int16_t> samples;
    if (player->atrac) player->atrac->decode(data.data() + kHeader, 2, samples);
    samples.resize(kAudioBytes / 2); // silence for a damaged frame
    ctx->mem->write_block(out, samples.data(), kAudioBytes);
    if (unit->shown_at) player->audio_time = std::max<int64_t>(0, *unit->shown_at - player->info.start_time);
    else player->audio_time = player->audio_time < 0 ? player->picture_time : player->audio_time + kSoundTime;
    finish(ctx, 0);
}
void scePsmfPlayerGetAudioOutSize(CpuContext* ctx) {
    if (find_player(ctx)) ctx->r[2] = kAudioBytes;
}

void scePsmfPlayerGetCurrentStatus(CpuContext* ctx) {
    if (const Player* const player = find_player(ctx)) ctx->r[2] = static_cast<uint32_t>(player->status);
}
void scePsmfPlayerGetCurrentPts(CpuContext* ctx) {
    const Player* const player = find_player(ctx, {Status::Ready, Status::Playing, Status::Finished});
    if (!player) return;
    ctx->r[2] = kNoDataYet;
    if (player->status == Status::Ready || (!player->picture && player->status != Status::Finished)) return;
    ctx->r[2] = kBadPointer;
    if (!guest_range_valid(ctx->mem, ctx->r[5], 8)) return;
    ctx->mem->write_u32(ctx->r[5], static_cast<uint32_t>(player->picture_time));
    ctx->r[2] = 0;
}

bool store_pair(CpuContext* ctx, int32_t first, int32_t second) {
    ctx->r[2] = kBadPointer;
    if (!guest_range_valid(ctx->mem, ctx->r[5], 4) || !guest_range_valid(ctx->mem, ctx->r[6], 4)) return false;
    ctx->mem->write_u32(ctx->r[5], static_cast<uint32_t>(first));
    ctx->mem->write_u32(ctx->r[6], static_cast<uint32_t>(second));
    ctx->r[2] = 0;
    return true;
}
void scePsmfPlayerGetCurrentPlayMode(CpuContext* ctx) {
    if (const Player* const player = find_player(ctx)) {
        store_pair(ctx, static_cast<int32_t>(player->play_mode), player->speed);
    }
}
void scePsmfPlayerGetCurrentVideoStream(CpuContext* ctx) {
    const Player* const player = find_player(ctx, {Status::Ready, Status::Playing, Status::Finished});
    if (player) store_pair(ctx, player->video_stream < 0 ? -1 : 0, player->video_stream);
}
void scePsmfPlayerGetCurrentAudioStream(CpuContext* ctx) {
    const Player* const player = find_player(ctx, {Status::Ready, Status::Playing, Status::Finished});
    if (player) store_pair(ctx, player->audio_stream < 0 ? -1 : 1, player->audio_stream);
}

void scePsmfPlayerChangePlayMode(CpuContext* ctx) {
    Player* const player = find_player(ctx, {Status::Playing, Status::Finished});
    if (!player) return;
    const uint32_t mode = ctx->r[5];
    if (mode > kRewind) {
        finish(ctx, kBadStream);
        return;
    }
    if (mode == kForward || mode == kRewind) {
        finish(ctx, kUnsupported);
        return;
    }
    player->play_mode = mode;
    player->step_once = mode == kStep || mode == kPause;
    player->shown_in = 0;
    finish(ctx, 0);
}

/// Another stream while playing, which needs entry points in the video.
void select_stream(CpuContext* ctx, bool video, std::optional<uint32_t> number) {
    Player* const player = find_player(ctx, {Status::Playing});
    if (!player) return;
    const uint32_t type = video ? 0 : 1, count = count_streams(*player, type);
    int32_t& current = video ? player->video_stream : player->audio_stream;
    const bool can_jump = !get_stream(*player, 0, static_cast<uint32_t>(player->video_stream)).entry_points.empty();
    if (!can_jump || count < 2) {
        ctx->r[2] = kUnsupported;
        return;
    }
    const uint32_t wanted = number.value_or((static_cast<uint32_t>(current) + 1) % count);
    if (wanted >= count) {
        finish(ctx, kBadStream);
        return;
    }
    const media::StreamId id = get_stream(*player, type, wanted).id;
    player->packets->remove_stream(video ? player->video_id : player->audio_id);
    (video ? player->video_id : player->audio_id) = id;
    player->packets->add_stream(id);
    current = static_cast<int32_t>(wanted);
    finish(ctx, 0);
}
void scePsmfPlayerSelectVideo(CpuContext* ctx) { select_stream(ctx, true, std::nullopt); }
void scePsmfPlayerSelectAudio(CpuContext* ctx) { select_stream(ctx, false, std::nullopt); }
void scePsmfPlayerSelectSpecificVideo(CpuContext* ctx) { select_stream(ctx, true, ctx->r[6]); }
void scePsmfPlayerSelectSpecificAudio(CpuContext* ctx) { select_stream(ctx, false, ctx->r[6]); }

void not_done(CpuContext* ctx) { ctx->r[2] = 0; }

} // namespace

void register_sce_psmf_player(nid::NidRegistry& reg) {
    reg.register_by_name("scePsmfPlayer", "scePsmfPlayerCreate", &scePsmfPlayerCreate, true);
    reg.register_by_name("scePsmfPlayer", "scePsmfPlayerDelete", &scePsmfPlayerDelete, true);
    reg.register_by_name("scePsmfPlayer", "scePsmfPlayerSetTempBuf", &scePsmfPlayerSetTempBuf, true);
    reg.register_by_name("scePsmfPlayer", "scePsmfPlayerSetPsmf", &scePsmfPlayerSetPsmf, true);
    reg.register_by_name("scePsmfPlayer", "scePsmfPlayerSetPsmfCB", &scePsmfPlayerSetPsmf, true);
    reg.register_by_name("scePsmfPlayer", "scePsmfPlayerSetPsmfOffset", &scePsmfPlayerSetPsmfOffset, true);
    reg.register_by_name("scePsmfPlayer", "scePsmfPlayerSetPsmfOffsetCB", &scePsmfPlayerSetPsmfOffset, true);
    reg.register_by_name("scePsmfPlayer", "scePsmfPlayerReleasePsmf", &scePsmfPlayerReleasePsmf, true);
    reg.register_by_name("scePsmfPlayer", "scePsmfPlayerGetPsmfInfo", &scePsmfPlayerGetPsmfInfo, true);
    reg.register_by_name("scePsmfPlayer", "scePsmfPlayerConfigPlayer", &scePsmfPlayerConfigPlayer, true);
    reg.register_by_name("scePsmfPlayer", "scePsmfPlayerStart", &scePsmfPlayerStart, true);
    reg.register_by_name("scePsmfPlayer", "scePsmfPlayerStop", &scePsmfPlayerStop, true);
    reg.register_by_name("scePsmfPlayer", "scePsmfPlayerBreak", &scePsmfPlayerBreak, true);
    reg.register_by_name("scePsmfPlayer", "scePsmfPlayerUpdate", &scePsmfPlayerUpdate, true);
    reg.register_by_name("scePsmfPlayer", "scePsmfPlayerGetVideoData", &scePsmfPlayerGetVideoData, true);
    reg.register_by_name("scePsmfPlayer", "scePsmfPlayerGetAudioData", &scePsmfPlayerGetAudioData, true);
    reg.register_by_name("scePsmfPlayer", "scePsmfPlayerGetAudioOutSize", &scePsmfPlayerGetAudioOutSize, true);
    reg.register_by_name("scePsmfPlayer", "scePsmfPlayerGetCurrentStatus", &scePsmfPlayerGetCurrentStatus, true);
    reg.register_by_name("scePsmfPlayer", "scePsmfPlayerGetCurrentPts", &scePsmfPlayerGetCurrentPts, true);
    reg.register_by_name("scePsmfPlayer", "scePsmfPlayerGetCurrentPlayMode", &scePsmfPlayerGetCurrentPlayMode, true);
    reg.register_by_name("scePsmfPlayer", "scePsmfPlayerGetCurrentVideoStream", &scePsmfPlayerGetCurrentVideoStream, true);
    reg.register_by_name("scePsmfPlayer", "scePsmfPlayerGetCurrentAudioStream", &scePsmfPlayerGetCurrentAudioStream, true);
    reg.register_by_name("scePsmfPlayer", "scePsmfPlayerChangePlayMode", &scePsmfPlayerChangePlayMode, true);
    reg.register_by_name("scePsmfPlayer", "scePsmfPlayerSelectVideo", &scePsmfPlayerSelectVideo, true);
    reg.register_by_name("scePsmfPlayer", "scePsmfPlayerSelectAudio", &scePsmfPlayerSelectAudio, true);
    reg.register_by_name("scePsmfPlayer", "scePsmfPlayerSelectSpecificVideo", &scePsmfPlayerSelectSpecificVideo, true);
    reg.register_by_name("scePsmfPlayer", "scePsmfPlayerSelectSpecificAudio", &scePsmfPlayerSelectSpecificAudio, true);
    reg.register_by_name("scePsmfPlayer", "__PsmfPlayerFinish", &not_done, true); // does nothing yet
}

} // namespace anypsp::prx
