# RF Lab — Vendor-Independent C++20 RF Test & Measurement Framework

**RF Lab** is a Modern C++20, vendor-independent RF test & measurement framework, hardware control engine, C11/Python SDK, headless CLI, native **MCP (Model Context Protocol)** server, physics-modeled 14-instrument virtual bench simulator, and air-gapped **RF Lab Studio** desktop workstation (TofuPilot Station UI, Neutral Zinc Dark default + Crisp Light toggle).

Built to replace vendor-locked legacy test software (Keysight PathWave / BenchVue / VEE / NI LabVIEW) across mixed benchtop (**VISA / Raw TCP-SCPI / HiSLIP**) and modular (**PXIe / IVI-C**) RF hardware.

![RF Lab Studio](docs/screenshots/studio-runs-dark.png)

## Capabilities

- **14 Instrument Roles:** `Source`, `Pin`, `Pout`, `Bias`, `Chronograph`, `VNA`, `SpectrumAnalyzer`, `SwitchMatrix`, `NoiseSource`, `Oscilloscope`, `AWG`, `LoadPullTuner`, `WaferProber`, `AuxSource`.
- **202 Real Manufacturer Driver Profiles (`profiles/`):** Data-driven JSON SCPI/TSP/PXIe profiles across 12 categories and 23 brands (Keysight, Rohde & Schwarz, Anritsu, Tektronix, Keithley, NI, Maury, Focus, FormFactor, MPI, Copper Mountain, Boonton, LadyBug, Signal Hound, Mini-Circuits, Pickering, Gigatronics, Holzworth, Rigol, Siglent, SRS, Tabor, Berkeley Nucleonics) with anchored `*IDN?` matching, case-sensitive SI-prefix/sentinel output parsing, `*OPT?` & `? MIN/MAX` live probing, and TX/RX SCPI wire-trace logging.
- **14 RF Measurement Workflows + Pass/Marginal/Fail Spec Grading:**
  1. CW Power Sweep & closed-loop power leveling
  2. Pulsed Power Sweep (Chronograph DAG-validated timing)
  3. P1dB / P3dB / Psat & PAE / Drain Efficiency
  4. 2-Port 12-Term Rytting SOLT VNA S-Parameters (`.s1p`/`.s2p`, Möbius/Redheffer de-embedding)
  5. Spectrum Harmonics (HD2–HD5)
  6. ACPR & Channel Power
  7. Multi-Port Switch Matrix Sweeps (cold-switch interlock across all RF emitters)
  8. Noise Figure (Y-Factor & Friis 2-stage de-embedding)
  9. Two-Tone IMD3 / OIP3 / SFDR
  10. SSB Phase Noise & RMS Timing Jitter
  11. 4-Port Mixed-Mode VNA (`.s4p` Bockelman–Eisenstadt `SDD/SDC/SCD/SCC`, Engen–Hoer TRL, IFFT TDR)
  12. 64-QAM IQ Modulation, EVM/MER, Eye Diagram & ILA Memory-Polynomial DPD
  13. Load-Pull Impedance Tuning & Smith Contours (Gain, Pout, PAE)
  14. On-Wafer Prober Die Map (chuck lift/lower bias-down interlock)
- **Universal Zero-SDK Transport (`rflab-transport`):** Dynamic `LOAD_LIBRARY_SEARCH_SYSTEM32` loader for `visa64.dll`/`ktvisa64.dll`/`niVisa64.dll`, native WinSock2 Raw TCP/SCPI (`5025`) & IVI-6.1 HiSLIP (`4880`), dynamic PXIe/IVI-C DLL host (`niRFSG_64.dll`, `niRFSA_64.dll`, `nidcpower_64.dll`, `IviRFSigGen_64.dll`), and pure-C external plugin ABI (`sdk/rflab_plugin.h`).
- **RF Lab Studio & Native MCP Server (`rflab-studio.exe`, `rflab-server.exe`):**
  - 1-click Edge WebView2 App Mode launcher (`rflab-studio.exe`) auto-starts a security-hardened loopback server + 14-instrument virtual sandbox with zero manual setup.
  - Native **MCP JSON-RPC 2.0** over stdio (`rflab-server.exe --mcp`) and HTTP (`POST /mcp`).
- **Enterprise Air-Gapped Security:**
  - Loopback-only `127.0.0.1` binding (`SO_EXCLUSIVEADDRUSE` on Windows), 256-bit `BCryptGenRandom` Bearer token passed via `RFLAB_SESSION_TOKEN` env var (never leaked in CLI args or SSE query strings).
  - Strict same-scheme/same-port `Origin` & `Host` validation, RFC 9112 request-smuggling rejection, strict CSP (`script-src 'self'`, zero external CDNs), canonical path jails on static assets, `.s2p` loads, and `rflab-exports/` outputs.
  - MCP starts **disarmed (`mcp_armed_for_rf = false`)**, exposes zero raw SCPI injection tools, enforces immutable hardware safety ceilings (`<= +25 dBm`, `<= 35 V`, `<= 2.5 A`, `<= 100 mA` gate, GaN pinch-off sequencing), and writes a structured JSONL audit log.

---

## Option A: Run Portable Windows Release (Zero Install)

Unzip `RF-Lab-Studio-win64.zip` anywhere (for example `C:\Users\Administrator\rf-lab-studio\`) and double-click **`Launch RF Lab Studio.bat`** or run:

```powershell
.\rflab-studio.exe
```

No compiler, Node.js, or VISA runtime is required to launch the desktop app or connect to TCP/HiSLIP instruments.

---

## Option B: Build From Source (Windows MSVC 2022 + CMake + Ninja + Node.js)

From the repository root (for example `C:\Users\Administrator\rf-lab`):

```powershell
# 1. Build air-gapped RF Lab Studio frontend (apps/rflab-studio/dist)
Push-Location apps\rflab-studio
npm ci
npx tsc --noEmit
npm run build
Pop-Location

# 2. Configure & build C++20 Release binaries (MSVC 2022 + Ninja)
cmd /c '"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" && cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build --parallel'

# 3. Run all 9 CTest verification suites
ctest --test-dir build --output-on-failure

# 4. Launch RF Lab Studio desktop app
.\build\bin\rflab-studio.exe

# 5. Headless verification / CLI / Python SDK / MCP stdio
.\build\bin\rflab-studio.exe --smoke-test
.\build\bin\rflab-cli.exe demo --out build\demo_out
python sdk\python\rflab.py
.\build\bin\rflab-server.exe --mcp

# 6. Build portable Windows release zip + clean source zip (output in release/)
powershell -ExecutionPolicy Bypass -File scripts\package_release.ps1
```
