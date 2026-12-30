# Wozix on the Apple //e — December 2026

[Back to Wozix](../README.md) · Development notes through December 29

The first big performance problem wasn't 3D graphics. It was listing a directory.

## December 14 · A name and a face

The project took the name Wozix. Rocky got his glasses, sneakers and a black T-shirt bearing the winged WZ. The [original artwork](../assets/wozix-rocky.png) pairs him with the wordmark.

## December 19–23 · Making the shell usable

Profiling a long directory listing exposed an unexpected cost: asking for a directory's size could make the filesystem build the listing itself. Even a command that printed only a few lines paid to load its executable and clear its scratch space. We started separating startup, filesystem work and terminal output in the benchmarks.

| Workload on the physical //e | Dec 19 | Dec 23 |
| --- | ---: | ---: |
| Cold boot to remote login readiness | 85.24 s | 72.77 s |
| `ls /` (cold) | 8.86 s | 3.41 s |
| `ls -al /` | 14.53 s | 5.16 s |
| `du /bin` | 20.25 s | 6.65 s |

These are snapshots of different development builds, not isolated tests of one patch. The December 23 run also exercised a serial session and a network session alongside two additional shells. That's four concurrent shells, not four simultaneous network logins.

## Late December · Giving the 65C02 a hand

An A2Pico2 running custom firmware became our Wozix Processing Unit (WPU). On the physical machine, hashing a warm 64 KiB file with `sha256sum` took 178.60 seconds in software and 15.98 seconds with the WPU. That includes reading the file. Once the hashing got fast, moving the data became a much bigger part of the job.

We saw the same tradeoff in graphics. WozGL, our experimental fixed-point drawing interface, can send a small geometry request to the WPU instead of asking the 65C02 to rotate every vertex. We've run the spinning torus in low-resolution graphics on real hardware. WozGL is not an OpenGL implementation.

## December 29 · Making room for high resolution

The two native high-resolution display pages occupy main memory from `$2000` through `$5FFF`. Our resident kernel was already using that space. Double high resolution also needs auxiliary memory that we used for virtual consoles.

We began moving kernel code into banked RAM and testing ways to update only the bytes that changed on the destination video page. With two alternating pages, that usually means comparing against the frame from **two** presentations ago. Comparing against the picture currently on screen can leave trails.

The kernel bank foundation and portable renderer reached development builds. Native high-resolution and double-high-resolution graphics under live Wozix remain work in progress. Emulator transfer timings aren't physical frame rates.

## Reference machine

| Component | Role |
| --- | --- |
| Enhanced Apple //e, 65C02 at 1.023 MHz | Runs Wozix and applications |
| 4 MiB RamWorks | Banked memory for processes and system services |
| A2Pico2 with SmartPort storage | Direct boot and Minix filesystem |
| Super Serial Card and Uthernet II | Serial console and Ethernet |
| A2FPGA Multicard | HDMI capture and Mockingboard-compatible timer |
| Second A2Pico2 with experimental firmware | Compute and graphics offload |

The design goal is to keep applications independent of the particular expansion cards installed. The next test is a native CRT demo with a responsive shell running beside it.
