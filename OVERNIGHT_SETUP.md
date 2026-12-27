# AnyPSP overnight setup

This package targets the existing AnyPSP checkout and the existing OpenCode/Strata configuration. It has not been launched or tested with model inference.

## Prepare

1. Finish downloading Muse-Glimmer in Strata. Load it with a 128K context and start Strata's local API server at `http://127.0.0.1:8080/v1`.
2. Ensure `opencode`, Git, Python and CMake are available. If Strata requires authentication and its local saved key is unavailable, set `STRATA_API_KEY` in the current PowerShell session. The launcher does not write the key into the repository.
3. Place the setup files in the AnyPSP repository root. The checkpoint belongs at `docs/dev/OVERNIGHT_STATUS.md`. The archive contains these relative paths.

## Check without launching

```powershell
cd "C:\Users\alaco\Documents\Codex\2026-12-27\at-t\work\AnyPSP"
.\Start-AnyPSP-Overnight.ps1 -PrepareOnly
```

This checks local model metadata without starting OpenCode or requesting inference. Use `-BaseUrl` for another loopback endpoint and `-ModelId` for an exact advertised ID if needed.

## Start when ready

```powershell
.\Start-AnyPSP-Overnight.ps1
```

Use `-Hours 12` for a longer session. The launcher writes pass logs under `.git/overnight-logs/` and starts new passes until the duration has elapsed. A pass can run beyond the deadline. It stops after three consecutive failures or three passes with no detectable progress. Keep the computer awake and the Strata server available.

The prompt directs OpenCode to preserve existing changes, maintain the checkpoint and leave commits and pushes for review. The project configuration selects the local Strata provider, disables the unrelated Roblox MCP and requests public web search through TinyFish. Tool and model compatibility still depend on the installed OpenCode and Strata versions.
