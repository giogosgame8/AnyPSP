# Firmware driver exports

The 401 previously pending NIDs below resolve to 100 APIs. PSP firmware versions can assign different NIDs to the same operation. These aliases use shared implementations so a setting written through one version is visible through another.

| Library | Previously pending NIDs | Distinct APIs | Behavior |
|---|---:|---:|---|
| `scePower_driver` | 120 | 39 | Clocks, battery readings, idle timers, WLAN power and volatile memory |
| `sceDisplay_driver` | 108 | 21 | Framebuffers, brightness, display hold, scanlines and vertical blanking |
| `sceHprm_driver` | 73 | 10 | Headset detection, remote keys, latch reads and idle cancellation |
| `sceImpose_driver` | 61 | 16 | Language, system settings, popups and battery icon |
| `sceRtc_driver` | 12 | 4 | Time conversion, resolution and tick arithmetic |
| `sceCtrl_driver` | 10 | 4 | Positive and negative input samples |
| `SysMemForKernel` | 10 | 5 | Partition allocations, block lookup, free space and devkit version |
| `sceAudio_driver` | 7 | 1 | Remaining samples on the Output2 channel |

The progress map also counts 16 former offline registrations that now share working handlers for display enablement, remote input, system settings and WLAN power.

## How to check the mappings

The reference IDs come from the [PSPLibDoc library records](https://github.com/pspdev/psplibdoc/tree/e8b1ff001066502ae31721064ea4512ffc964547/PSPLibDoc/kd). Follow [public firmware ID pairs](https://github.com/pspdev/psplibdoc/blob/e8b1ff001066502ae31721064ea4512ffc964547/obfuscation_pairs.csv) within the same library to connect a raw import to its named reference. These inferred pairs are evidence of compatibility and can contain errors. The mapping for `sceHprmGetIdleCancelKey` uses the [ARK-4 6.60 table](https://github.com/PSP-Archive/ARK-4/blob/7c03c3735503dc3fad999f4687b890fefef6467d/core/systemctrl/src/nid_660_data.c#L1064) directly.

The [synthetic driver tests](../../tests/unit/test_driver_exports.cpp) exercise the final registry after all catalogs load. For a complete runtime listing, configure CMake with `-DANYPSP_BUILD_NID_AUDIT=ON` and run `anypsp-nid-dump`. The map counts source registrations, while the runtime keeps a single entry for each library and ID.

## Simulation limits

- The default virtual battery is full and the remote is disconnected. A host can supply [battery readings](../../core/libs/prx/scePower/sce_power.hpp) and [remote samples](../../core/libs/prx/scePeripheral/sce_peripheral.hpp) on the emulation thread. Remote input follows the [public homebrew key and latch interface](https://github.com/pspdev/pspsdk/blob/master/src/hprm/psphprm.h). The four latch words follow the controller model. WLAN activity represents virtual power state only.
- The display estimates scanline position using a monotonic clock and [286 lines per frame](https://emudocs.layle.dev/PSP/Display/). Vsync uses the blanking interval. Explicit waits advance the virtual frame count. Timing is approximate.
- Kernel memory uses AnyPSP’s existing linear virtual heap. The free-space queries report the space left in that heap. Hardware compatibility has not been tested on a PSP.

## Import index

### scePower_driver

| API | Reference ID | Resolved NIDs |
|---|---|---|
| `scePowerGetBacklightMaximum` | `442BFBAC` | `37DB24B5`, `4084E678`, `57F6311D` |
| `scePowerGetBatteryChargeCycle` | `CB49F5CE` | `78B3BB42`, `9327F8BA`, `A73D777D` |
| `scePowerGetBatteryChargingStatus` | `B4432BC8` | `481F5556`, `5D9E954F`, `D2B3ACAD` |
| `scePowerGetBatteryElec` | `862AE1A6` | `7658EE77`, `C3EC1F7D`, `DC73B503` |
| `scePowerGetBatteryFullCapacity` | `FD18A0FF` | `266A2BFC`, `6E7E0056`, `9E29D658` |
| `scePowerGetBatteryLifePercent` | `2085D15D` | `2CBFA597`, `9D6E86BC`, `E5F8596E` |
| `scePowerGetBatteryLifeTime` | `8EFB3FA2` | `B3C30947`, `BAE3FAFE`, `C8749D1A` |
| `scePowerGetBatteryRemainCapacity` | `94F5A53F` | `08EC482C`, `B6782EAE`, `EE26AD30` |
| `scePowerGetBatteryTemp` | `28E12023` | `29D27698`, `C8324682`, `E66978D7` |
| `scePowerGetBatteryVolt` | `483CE86B` | `3C7B0B84`, `4A1118E1`, `8BF3F16C` |
| `scePowerGetBusClockFrequencyFloat` | `9BADB3EB` | `279FD567`, `CC998F67`, `F70847A4` |
| `scePowerGetBusClockFrequencyInt` | `BD681969` | `5DCA9C95`, `9F53A71F`, `BF5BA7FC` |
| `scePowerGetCallbackMode` | `BAFA3DF0` | `75E2A155`, `86A42EB0`, `89CE8C73` |
| `scePowerGetCpuClockFrequencyFloat` | `B1A52C83` | `4CAE06EF`, `AA3E3459`, `B7C54B9A` |
| `scePowerGetForceSuspendCapacity` | `E8E4E204` | `9E77DDBA`, `B0448543`, `BE3AEA7F` |
| `scePowerGetIdleTimer` | `EDC13FE5` | `3C0B1828`, `775EBCF8`, `B361215A` |
| `scePowerGetInnerTemp` | `23436A4A` | `4AA479BE`, `552DA46D`, `D53D1FB6` |
| `scePowerGetLowBatteryCapacity` | `B999184C` | `00B50FFA`, `55D75FF5`, `8BDEC501` |
| `scePowerGetPllClockFrequencyFloat` | `EA382A27` | `666E6BE3`, `735DFD94`, `DA5445B6` |
| `scePowerGetPllClockFrequencyInt` | `34F9C463` | `BA93F79B`, `DCC6E49B`, `EF866AF8` |
| `scePowerGetPowerSwMode` | `165CE085` | `92030113`, `F39FA6C9`, `F8C90C8B` |
| `scePowerGetWlanActivity` | `2B51FE2F` | `2B51FE2F`, `2C6EBF4B`, `9377FDEE`, `CE9C5F0E` |
| `scePowerIdleTimerDisable` | `972CE941` | `21361196`, `3646A163`, `6751719C` |
| `scePowerIdleTimerEnable` | `7F30B3B1` | `25C15BDD`, `69513373`, `8D6399AB` |
| `scePowerIsBatteryCharging` | `1E490401` | `27B07A6B`, `5202A826`, `AB842949` |
| `scePowerIsBatteryExist` | `0AFD0D8B` | `81DCA5A5`, `AAD174A8`, `BC8823E8` |
| `scePowerIsLowBattery` | `D3075926` | `279492B3`, `DE18E7C0`, `F5E65968` |
| `scePowerIsPowerOnline` | `87440F5E` | `7F480684`, `C6508E38`, `F8C9FAF5` |
| `scePowerIsSuspendRequired` | `78A1A796` | `48CF237C`, `9E09D19B`, `F36E1F37` |
| `scePowerSetBusClockFrequency` | `B8D7B3FB` | `BEA1E507`, `C5371DAD`, `FE5950D2` |
| `scePowerSetCallbackMode` | `A9D22232` | `224153D1`, `DB086E2B`, `F1D325EB` |
| `scePowerSetCpuClockFrequency` | `843FBF43` | `37DCC2DA`, `473DE4F3`, `8BDCB4CB` |
| `scePowerSetPowerSwMode` | `0CD21B1F` | `5D5E3BF3`, `8B7A117B`, `9E08030B` |
| `scePowerTick` | `EFD3C963` | `6C4F9920`, `938995C8`, `E59EF335` |
| `scePowerVolatileMemLock` | `23C31FFE` | `12FFFD34`, `503F08C9`, `6A80F769` |
| `scePowerVolatileMemTryLock` | `FA97A599` | `37DB9C37`, `62FC6634`, `74035D33` |
| `scePowerVolatileMemUnlock` | `B3EDD801` | `189269CE`, `88D4244D`, `8E71E273` |
| `scePowerWlanActivate` | `6D2CA84B` | `2638EF48`, `6121DF53`, `9D3E1FCF`, `A8909AE1` |
| `scePowerWlanDeactivate` | `23BB0A60` | `5D311801`, `8C6BEFD9`, `9FBAEE3D`, `BB9E6960` |

### sceDisplay_driver

| API | Reference ID | Resolved NIDs |
|---|---|---|
| `sceDisplayAdjustAccumulatedHcount` | `A83EF139` | `2F4E7DF1`, `575B0CC5`, `9DCC52A9`, `AB7A86FF`, `F7774813` |
| `sceDisplayDisable` | `681EE6A7` | `090EA0E9`, `289E3C95`, `2A1826A2`, `33B620AF`, `492F1836`, `D4EF6579` |
| `sceDisplayEnable` | `432D133F` | `117C3E2C`, `26FAB0BB`, `A20A245E`, `A70E2B3C`, `B19B0DC2`, `C3B837E6` |
| `sceDisplayGetAccumulatedHcount` | `210EAB3A` | `2F06E30B`, `55ABAE06`, `7A3E7402`, `BBC7D1BE`, `D9E92E8B` |
| `sceDisplayGetBrightness` | `31C4BAA8` | `1A1A282F`, `3A5621E0`, `43BA0974`, `8252BD8A`, `84382BBD` |
| `sceDisplayGetCurrentHcount` | `773DD3A3` | `1C6135B2`, `1C93147A`, `7448FC95`, `A87F508D`, `D428C253` |
| `sceDisplayGetFrameBuf` | `EEDA2E54` | `08A10838`, `64EE9BF2`, `77C32A60`, `A9ABB1F3`, `D8D2FD35` |
| `sceDisplayGetFramePerSec` | `DBA6C4C4` | `0D3248C1`, `6ED9CDA2`, `834E1E75`, `D41F8847`, `F698156C` |
| `sceDisplayGetResumeMode` | `BF79F646` | `29A9BA8E`, `C7449A61`, `E1B2D7D3`, `FA4AE329`, `FAFF79B3` |
| `sceDisplayGetVcount` | `9C6EAAD7` | `21F912F4`, `34E00E94`, `543B7FBC`, `82DE8125`, `FE630CDB` |
| `sceDisplayIsForeground` | `B4F378FA` | `181BD8B4`, `2D859B86`, `4E57C019`, `B550528B`, `BE113A99` |
| `sceDisplayIsVblank` | `4D4E10EC` | `1FE44ED4`, `59456A3E`, `A71B480A`, `BB8FD5C9`, `C60BC112` |
| `sceDisplayIsVsync` | `21038913` | `25E5D20C`, `4E6526A4`, `53B15CE0`, `800E01C6`, `A1431AE2` |
| `sceDisplaySetBrightness` | `9E3C6DC6` | `3EBB7138`, `5E55F138`, `60112E07`, `89FD2128`, `D8C3A433`, `FF5A5D52` |
| `sceDisplaySetFrameBuf` | `289D82FE` | `041D4C9E`, `37533141`, `A231DB56`, `BA0BDA3D`, `CC3F5ECB` |
| `sceDisplaySetHoldMode` | `7ED59BC4` | `3E6CDD52`, `73CA5F45`, `92C26DAF`, `9998581A`, `C7161CF7` |
| `sceDisplaySetResumeMode` | `A544C486` | `234D3818`, `3DABE438`, `84793E73`, `AAC50D73`, `DAB3B3AD` |
| `sceDisplayWaitVblank` | `36CDFADE` | `072413AE`, `4E279920`, `B6C8FD75`, `ECFADEAB`, `FBDA7A1E` |
| `sceDisplayWaitVblankCB` | `8EB9EC49` | `01BC0BC1`, `0DC95FF8`, `770DF790`, `A10EABE8`, `FE14E0D7` |
| `sceDisplayWaitVblankStart` | `984C27E7` | `2B4FF881`, `2C21C28E`, `61CEBA97`, `63CA4B93`, `C30D327D` |
| `sceDisplayWaitVblankStartCB` | `46F186C3` | `0F82D90A`, `19D6669A`, `3E4B1B28`, `AEF4D2C8`, `E2D3104E` |

### sceHprm_driver

| API | Reference ID | Resolved NIDs |
|---|---|---|
| `sceHprmGetCableType` | `C1777D84` | `404D9DE4`, `62CDFB12`, `8660B535`, `8BF555E5`, `A742948B`, `ADE4B1F4`, `B2BEADB8`, `F5DBC7AA` |
| `sceHprmGetHpDetect` | `71B5FB67` | `370DDC12`, `57DABC13`, `8A898B38`, `9975BBAE`, `B05CD4A2`, `B94389F6`, `C91124C7`, `CA90EB48` |
| `sceHprmGetIdleCancelKey` | `971AE8FB` | `D3F17366` |
| `sceHprmIsHeadphoneExist` | `7E69EDA4` | `11941056`, `2E49469C`, `3459F450`, `53E366EB`, `8F2559DE`, `9024F74C`, `EB94C2B6`, `FA4A25A7` |
| `sceHprmIsMicrophoneExist` | `219C58F1` | `52C355F7`, `5A71AC93`, `9B916290`, `AA6C1367`, `AD158331`, `E0F76A26`, `F15E1F4D`, `F526CE88` |
| `sceHprmIsRemoteExist` | `208DB1BD` | `0682085A`, `4C9BEDA4`, `7FA77FBD`, `BC8B81EF`, `E74DF62C`, `EFCFD0C5`, `F430D614`, `F7FA0802` |
| `sceHprmPeekLatch` | `2BCEC83E` | `00CFE490`, `0611587F`, `1F64B227`, `5C2303A1`, `8C882D86`, `A6751FC1`, `F4191F6D`, `F9CF4242` |
| `sceHprmReadLatch` | `40D2F9F0` | `370C1FC7`, `5FC5E53B`, `605DEA7A`, `8C728076`, `A176B12D`, `A3A87975`, `A6E8D4F0`, `E9B776BE` |
| `sceHprmReset` | `4D1E622C` | `01B664C1`, `1F631BD7`, `3A15B093`, `47C9A7FF`, `96FA0B2F`, `B192B250`, `C00DE13F`, `ED8742E9` |
| `sceHprmSetIdleCancelKey` | `F04591FA` | `1E9B5518`, `220BD082`, `2F17A548`, `416A26D7`, `4A1FDBBE`, `5CE3A57B`, `9CCC5936`, `D3B636E5` |

### sceImpose_driver

| API | Reference ID | Resolved NIDs |
|---|---|---|
| `sceImposeChanges` | `B415FC59` | `257ECCE2`, `44F17A7A`, `55864BD7` |
| `sceImposeGetBacklightOffTime` | `8F6E3518` | `B658F454`, `BB27480D`, `C54F98F6`, `E1A76241` |
| `sceImposeGetBatteryIconStatus` | `8C943191` | `2FA77627`, `4D849B71`, `5557F4E2`, `EBC850AC` |
| `sceImposeGetHomePopup` | `0F341BE4` | `67544934`, `D99F01C4`, `E8004C90`, `E9A42056` |
| `sceImposeGetLanguageMode` | `24FD7BCF` | `7C972622`, `842309DD`, `C2D844B3`, `D33D92AF` |
| `sceImposeGetParam` | `531C9778` | `4C4DF719`, `C94AC8E2`, `FF62F893` |
| `sceImposeGetSpecialButtonMode` | `7084E72C` | `0D5F811D`, `6C41D4D6`, `90AB6874`, `D84F2983` |
| `sceImposeGetStatus` | `1B6E3400` | `1E4FCC78`, `6886A3B9`, `B3EAE8F0`, `DC6B1382` |
| `sceImposeGetUMDPopup` | `E0887BC8` | `454CB346`, `CFA708BD`, `EF4D1BC5`, `F13EE477` |
| `sceImposeSetBacklightOffTime` | `967F6D4A` | `37F3F1D2`, `8C6BEAF3`, `9954A241`, `B7315A5D` |
| `sceImposeSetHomePopup` | `5595A71A` | `5D93BBE4`, `5EF5BAF2`, `A33B9CB9`, `C08C41EF` |
| `sceImposeSetLanguageMode` | `36AA6E91` | `475FE7CA`, `B376EF7F`, `BF34567B`, `EC3F0727` |
| `sceImposeSetParam` | `810FB7FB` | `72524BDB`, `BC407F63`, `C5EA0BAC` |
| `sceImposeSetSpecialButtonMode` | `9DBCE0C4` | `013C56B8`, `08362264`, `6A35E462`, `BCF1D254` |
| `sceImposeSetStatus` | `9C8C6C81` | `01EF0650`, `2462EFE4`, `BB12F974`, `E1D3FCFA` |
| `sceImposeSetUMDPopup` | `72189C48` | `08492741`, `6513E3B5`, `9FF64142`, `D8CCF6D2` |

### sceRtc_driver

| API | Reference ID | Resolved NIDs |
|---|---|---|
| `sceRtcGetAccumlativeTime` | `029CA3B3` | `C0F36B91` |
| `sceRtcGetTickResolution` | `52AF26AA` | `BB63A22D`, `C66D9686`, `E7F1DBE3` |
| `sceRtcSetTick` | `C3143D3B` | `43F38ED8`, `99037763`, `C3143D3B`, `E7B3ABF4`, `F68B186D` |
| `sceRtcTickAddSeconds` | `B873ACBB` | `89FA4262`, `C2C55D5C`, `F6E4C8A6` |

### sceCtrl_driver

| API | Reference ID | Resolved NIDs |
|---|---|---|
| `sceCtrlPeekBufferNegative2` | `4DE537E9` | `4DE537E9`, `52404C02`, `6E552572` |
| `sceCtrlPeekBufferPositive` | `3A622550` | `18654FC0`, `3CA6922B` |
| `sceCtrlReadBufferNegative2` | `10BBEABD` | `10BBEABD`, `4870C6AF`, `F8508E92` |
| `sceCtrlReadBufferPositive` | `1F803938` | `9F3038AC`, `D073ECA4` |

### SysMemForKernel

| API | Reference ID | Resolved NIDs |
|---|---|---|
| `sceKernelAllocPartitionMemory` | `237DBD4F` | `4621A9CC`, `E5E18A99` |
| `sceKernelDevkitVersion` | `3FC9AE6A` | `5E8DCA05`, `FE9BC18B` |
| `sceKernelGetBlockHeadAddr` | `9D9A5BA1` | `52B54B93`, `FEB5C72B` |
| `sceKernelPartitionMaxFreeMemSize` | `E6581468` | `A25BF7A1`, `E10F21CF` |
| `sceKernelPartitionTotalFreeMemSize` | `9697CD32` | `35588461`, `7BE9653E` |

### sceAudio_driver

| API | Reference ID | Resolved NIDs |
|---|---|---|
| `sceAudioOutput2GetRestSample` | `4754D283` | `250F4101`, `4754D283`, `9FC0FD4F`, `A500F7F2`, `B90DB3A0`, `DF6CBA44`, `F4F443A2` |
