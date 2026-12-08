# SAEC Studio - GUI software for the Acoustic Impedance Test Tube
SAEC Studio is a pure‑C, cross‑platform application for real‑time audio capture, waveform visualization, and FFT‑based spectrum analysis. It uses:
- **PortAudio** for low‑latency audio I/O (ALSA on Linux, ASIO/WASAPI on Windows)
- **KissFFT** for fast real‑time FFT
- **GTK4 + Cairo** for a clean, responsive graphical interface.

It is designed as the software frontend for the acoustic impedance tube project, and serves as a general‑purpose audio visualizer and the starting point for more advanced DSP applications.

## Implemented Features

- 🎤 Real‑time microphone capture (default input device & Two-channel SAEC_DAQ)
- 📈 Live waveform displays (time domain)
- 📊 Live FFT spectrum displays (frequency domain)
- 🔄 Thread‑safe, lock‑free ring buffer for sample transfer
- 🧩 Modular C architecture (for audio, DSP, GUI, ring buffer)
- 🐧 Works on Linux (ALSA) and Windows (ASIO/WASAPI)
- 🖲️ Start/Stop stream control
- 📟️ Device selection to choose input device from dropdown (auto selects SAEC_DAQ)
- 🔊️ Excitation signal generator with freq range and amplitude sliders: 
   1. sine wave   ☑️
  2. linear sweep ☑️
  3. white noise  ☑️
  4. pink noise   ☑️
  5. logarithmic sweep ☑️
  6. Brownian noise (future)
- **Dark/Light theme toggle** – for comfortable viewing (activated based on System setting)
- **STM32 USB Audio support** – replaces PC mic stream with custom SAEC_DAQ streams.
- **Multi‑tab display** – separate tabs for waveforms, FFT spectra, Transfer Function and Transmission params.
- **Two-channel (stereo) input signal processing**
- **Cross‑spectrum & auto‑spectrum** – `S12`, `S11`, `S22` with Welch's spectral averaging
- **Transfer function** – `H12 = S12 / S11` on one-sided spectra
- **Coherence function** – `γ²(f)` to validate measurement quality
- **Complex pressure transmission coefficient** `Tp (f ) = |Tp (f )| exp[jφT (f )]`
- **Normal-incidence transmission loss** `T (f ) = |Tp (f )|2`
- **SPL attenuation** `Lp,2 (f ) = 20 log10 (|P2,rms (f )| / pref)`
- **Transmission phase response**
- **Group Delay**
- **Inferred energy absorption under perfect matching assumption** `α_inferred (f ) = 1 − T (f ) = 1 − |Tp (f )|2`

![snip_v0.4.0.png](snip_v0.4.0.png)
  
## Planned Features

### 🖥️ GUI Enhancements

- **Peak frequency marker** – click‑to‑measure dominant frequency
- **Data logging** – save raw WAV files, CSV with timestamps, and JSON metadata (sample info)
- **Export plots** – save waveforms/spectrums as PNG


### 📊 DSP Backend
- **Four channel input signal processing**


### 🔌 Hardware Integration
- **Simultaneous 4‑channel capture** – for full four‑microphone transmission loss measurements

## Dependencies

| Library | Purpose | Linux package | Windows (MSYS2) package |
|---------|---------|---------------|--------------------------|
| PortAudio | Audio I/O | `libportaudio2`, `portaudio19-dev` | `mingw-w64-ucrt-x86_64-portaudio` |
| GTK4 | GUI | `libgtk-4-dev` | `mingw-w64-ucrt-x86_64-gtk4` |
| Cairo | 2D drawing | `libcairo2-dev` | (included with GTK4) |
| KissFFT | FFT | bundled in `src/external/` | bundled in `src/external/` |

## Building

### On Linux (Debian/Ubuntu/Kali)

1. **Install dependencies**  
   ```bash
   sudo apt update
   sudo apt install cmake gcc libportaudio2 portaudio19-dev libgtk-4-dev libcairo2-dev
2. **clone the repo**
   ```bash
   git clone https://github.com/SAEC-Labs/ImpedanceTube.git
   cd SAEC_Studio
3. **buid with Cmake**
   ```bash
   mkdir build && cd build
   cmake ..
   make -j$(nproc)
4. Run the binary.

Note: You can also load the project as a Cmake project in your favorite IDE and build.

## On Windows - Native build with MSYS2
This method builds a native Windows executable inside the MSYS2 UCRT64 environment.

1. **Install MSYS2 from https://www.msys2.org/ and launch the UCRT64 terminal.**
2. **Install Dependencies**
   ```bash
   pacman -S git
   pacman -Syy
   pacman -S mingw-w64-ucrt-x86_64-cmake mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-portaudio mingw-w64-ucrt-x86_64-gtk4 mingw-w64-ucrt-x86_64-make mingw-w64-ucrt-x86_64-glib2 mingw-w64-ucrt-x86_64-pkg-config git
3. **clone and build**
   ```bash
   git clone https://github.com/SAEC-Labs/ImpedanceTube.git
   chdir ImpedanceTube/SAEC_Studio/
   mkdir build && chdir build
   cmake .. -G "MinGW Makefiles"
   make -j$(nproc)
4. **Run the `.exe` file**

## Usage
1. Plug in a microphone to PC(or use the built‑in one) or Plug in the in-house custom STM32 SAEC_DAQ for lab experiments.
2. Launch the software, preferrably via terminal to see stdout and stderr. Click the Start/Stop button.
3. Open the signal generator dropdown to generate a signal, will play on your inbuilt speaker or plugged in headphones.
    Adjust amplitude and duration and freq ranges for chirps.
4. Speak, whistle, or make noise, the waveforms and FFT spectrums update live as your speaker outputs the generating signal.
5. Open Transfer Function tab and click measure button to measure H12 and coherence.
6. Close the window or press Ctrl+C to exit.

## Known Issues (_features_)
1. **Mono** mode on Linux shows two streams (two waveforms & two FFT spectra). This is due to the default PulseAudio
   device that reports two channels even though the pc mic is physically mono, our the detection implemented is rather too fragile, making PulseAudio lock us in **Stereo** mode.
   RMS-based detection does not this everytime.

 

## Authors & Credits
1. **The awesome SAEC Team** – Bsc. Mechatronic Engineering students, DeKUT
2. **KissFFT** – Mark Borgerding (public domain / BSD)
3. **PortAudio** – PortAudio community (MIT)
4. **GTK** – The GTK team (LGPL)
5. **JetBrains s.r.o** - For renewing my CLion IDE Student's Licence to use for this dev work!

## License
See the `LICENSE` for details

