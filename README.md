# Dark Souls Remastered Stutter Fix v1.0.0

This standalone ASI suppresses the recurring Steam relationship rebuild during offline gameplay after the game completes its initial rebuild and the fix verifies the resulting snapshot. The initial native rebuild can still cause a single hitch. Returning to the title screen can trigger a native rebuild during the transition.

**Offline gameplay only.** Linux with Steam Proton was verified. Native Windows and live multiplayer remain untested. FPS Unlock is optional. Leave its `SkipIntro` setting disabled and let the stock startup logos play.

## Compatibility

| Setup | Status | Settings |
| --- | --- | --- |
| Steam on Linux with Proton, 60 FPS | Verified | Start Offline, stock logos, WinMM ASI loader |
| Proton with FPS Unlock v3.2.0 Remastered DX11, 120 FPS | Verified | `StartOffline=true`, `SkipIntro=false`, `MaxFPS=120`. [Official release](https://github.com/zofrea1/DS1-FPS-Unlock-PTDE-Remastered/releases/tag/v3.2.0-REMASTERED-DX11) |
| Proton with FPS Unlock v3.3.0, 120 FPS | Verified | `StartOffline=true`, `SkipIntro=false`, `FixNetworkTimers=true`, `MaxFPS=120`. [Official release](https://github.com/zofrea1/DS1-FPS-Unlock-PTDE-Remastered/releases/tag/v3.3.0) |
| FPS Unlock with `SkipIntro=true` | Unsupported | The ASI requires the stock logo sequence. Without that startup witness, stock relationship polling is expected to remain active. |
| Online fallback | Verified in network-isolated Wine 11.21 (Staging) fixtures | Starting online leaves stock polling active. A login request restores stock polling and filtering for the rest of the process. A fresh offline process restores suppression. |
| Native Windows | Untested | The ASI targets Windows x86-64. |
| Live multiplayer | Unvalidated | The fix supports offline gameplay only. |

SkipIntro development trials logged startup rejection and no refresh suppression. Those trials did not capture frame times.

The gameplay test environment was Fedora 44 with KDE Plasma on Wayland, an XWayland game window at 5120×1440, an AMD Radeon RX 7900 XTX, and an Intel Core i9-9900KF. Steam ran Proton Experimental `experimental-11.0-20261123b-x86_64` with prefix version `11.0-100`.

The verified Steam game executable is `DarkSoulsRemastered.exe` 1.03.1, SHA-256 `a45aaa36dd2f6cc151670a639ea5547043cf38ea79ff4178b963c6ed71f98d7b`. The ASI checks the executable before installing hooks.

## Install on Steam Proton

1. In the game, go to **System → Network Settings → Launch Setting → Start Offline**, then exit. In Steam, open the game's **Manage → Browse local files** menu to locate the folder containing `DarkSoulsRemastered.exe`.
2. Keep the downloaded ZIP and the accompanying `SHA256SUMS` together and run `sha256sum -c SHA256SUMS` in that folder. Extract the ZIP into a new, separate folder so its internal `SHA256SUMS` does not overwrite the download manifest. Run `sha256sum -c SHA256SUMS` in the extracted folder to verify its contents.
3. Use the x64 NoPDB build of Ultimate ASI Loader v10.1.2. The loader archive SHA-256 is `b0ba9ddb919ea41f206c3acfbb016264bfecbb4a1683a8c3529ce02eec330c9f`. Extract `dinput8.dll` from that archive and copy it to the game folder as `winmm.dll`. The resulting `winmm.dll` SHA-256 should be `f85af01776718fada6c3fb555b47d85239c3e81e0221f4af479983e5afa85776`. If a WinMM loader or its config is already present, back it up and check that it matches the intended setup before reusing or replacing it. [Official x64 NoPDB loader archive](https://github.com/ThirteenAG/Ultimate-ASI-Loader/releases/download/v10.1.2/Ultimate-ASI-Loader-NoPDB_x64.zip)
4. Copy `DSR-RelationshipFix.asi`, `DSR-RelationshipFix.ini`, and `winmm.ini` from this release into the game folder. Keep the loader's `DontLoadFromDllMain=1` setting. The optional official FPS Unlock DLL keeps its own `dinput8.dll` filename.
5. In the game folder, open `DSR-RelationshipFix.ini` and change `Enabled = 0` to `Enabled = 1` under `[RelationshipFix]`. With FPS Unlock installed, use the matching settings in the compatibility table.
6. In Steam **Properties → General → Launch Options**, use the matching Proton override below. Preserve your other launch options and merge any existing `WINEDLLOVERRIDES` entries into one assignment.

   Without FPS Unlock

   ```text
   WINEDLLOVERRIDES="winmm=n,b" %command%
   ```

   With FPS Unlock

   ```text
   WINEDLLOVERRIDES="winmm,dinput8=n,b" %command%
   ```

7. Launch the game and let the normal logo sequence play.

## Online fallback

A login request restores stock relationship polling and filtering for the remainder of the process, even if login fails or the game returns to offline mode. Network-isolated Wine fixtures exercised the actual refresh and membership hooks and matched 140 stock filtering decisions with zero supplemental `HasFriend` queries during fallback. A fresh process started offline restored refresh suppression. Live multiplayer was outside that test.

## Verify

Confirm the game reports offline mode and check `DSR-RelationshipFix.log` beside the ASI. The relevant messages appear in this order on a successful offline launch.

1. `stock startup logos active`
2. `offline prototype installed`
3. `lifecycle=offline launch confirmed`
4. `stock rebuild completed; snapshot_verified=1`
5. Repeated `skipped verified periodic refresh` messages during gameplay

The first skip follows the initial stock rebuild. The verified cadence was about 12 seconds at stock 60 FPS and with v3.3.0 at 120 FPS and `FixNetworkTimers=true`. With v3.2.0 at 120 FPS, skips were about six seconds apart.

## Measured performance

Offline Steam Proton gameplay samples captured with XWayland Present timestamps. Frame times use positive intervals between deduplicated presentations. The fix rows cover steady gameplay after the initial rebuild. Sample lengths differed.

| Setup | Sample | Median | P99 | Longest frame interval | Gaps ≥50 ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| Stock 60 FPS | 77.693 s | 16.616 ms | 27.917 ms | 1,725.650 ms | 13 |
| Stutter Fix, 60 FPS | 107.657 s | 16.672 ms | 17.291 ms | 34.128 ms | 0 |
| Stutter Fix + FPS Unlock v3.2.0, 120 FPS | 143.159 s | 8.333 ms | 8.759 ms | 38.003 ms | 0 |
| Stutter Fix + FPS Unlock v3.3.0, 120 FPS | 131.036 s | 8.333 ms | 8.745 ms | 25.058 ms | 0 |

Five stock gaps were about 1.7 seconds. The initial native rebuild in the three fix runs took between 1.676 and 1.723 seconds. The 120 FPS rows show compatibility with the optional frame-rate unlock.

## Troubleshoot

- **The log is missing.** Check that `DSR-RelationshipFix.asi` and the x64 `winmm.dll` sit beside the game executable. Verify the Proton override and check `WINMM.log` for the loader's plugin discovery.
- **The log reports disabled.** Check `Enabled = 1` in the ASI's INI and restart the game.
- **The log says `stock startup logos were not observed; offline decision may have passed; using stock behaviour` or `game window or stock startup logo path unavailable; offline decision cannot be verified`.** Close the game, set `SkipIntro=false` if FPS Unlock is installed, and let the stock startup logos play on the next launch. Look for `stock startup logos active` in the new log.
- **Verification fails or stutter keeps recurring.** Check that the game reports offline mode and that the log shows a verified snapshot and repeated skip messages. The fix leaves stock polling active until it has verified the offline state and the snapshot. If the log reports an unsupported executable, check the game executable checksum.
- **The log says `stock login requested; using stock polling for this process`.** Close the game and start a fresh process in offline mode to restore suppression.
- **There is a single early hitch.** The first stock rebuild still runs. Verify that subsequent refreshes are skipped.

Keep raw runtime logs private. If you share a diagnostic excerpt, remove local paths, account identifiers, and any other personal details first.

## Remove

Close the game. Set `Enabled = 0` to disable the fix. The ASI can still create a log while disabled. To uninstall it, follow these steps.

1. Remove `DSR-RelationshipFix.asi` and `DSR-RelationshipFix.ini` from the game folder.
2. Remove `DSR-RelationshipFix.log` and `DSR-RelationshipFix.log.prev` from the same folder if present. Remove `WINMM.log` if you no longer need the loader diagnostic log. If you keep the WinMM loader and want it to stop recreating that log, set `DebugLog=0` under `[GlobalSets]` in `winmm.ini`. If you also uninstall FPS Unlock, remove `DSR-FPS-Unlock.log` and `DSR-FPS-Unlock.log.prev` as well.
3. If this installation added the WinMM loader solely for the stutter fix, remove `winmm.dll` and `winmm.ini`. Restore any pre-existing loader files or settings you backed up. Keep FPS Unlock's `dinput8.dll` and INI if you still use it.
4. In Steam **Properties → General → Launch Options**, remove the `winmm` entry if the loader is no longer needed. If you are keeping FPS Unlock and it is your only DLL override, the remaining launch option is

   ```text
   WINEDLLOVERRIDES="dinput8=n,b" %command%
   ```

   Preserve any other launch options and DLL overrides you still use. If neither DLL override is needed, remove the assignment added for this setup or restore your previous launch options.

## Source and license

The source repository includes `BUILD.md` for the pinned, reproducible build. See `LICENSE` and `NOTICE.md` for licensing and attribution. [DSR Stutter Fix on GitHub](https://github.com/FartmanAndBurps/DSR-StutterFix)
