<!-- SPDX-License-Identifier: AGPL-3.0-only -->
<!-- Copyright (C) 2026 Alex.K. -->

# Installing `idf.py` (ESP-IDF Toolchain)

`idf.py` is not a standalone program: it ships with **ESP-IDF**, so "installing
`idf.py`" means installing ESP-IDF and the tools it needs. This project requires
ESP-IDF **v5.5.x** (`dependencies.lock` records `v5.5.3`; CI uses
`espressif/idf:release-v5.5`).

Two paths are documented below: **A. the manual install** (what the CI image does,
and what most Linux users want) and **B. the ESP-IDF Installation Manager**
(the official graphical/CLI installer).

---

## A. Manual install (Linux / macOS)

### 1. Install the OS packages (Ubuntu / Debian)

```bash
sudo apt-get update
sudo apt-get install -y git wget flex bison gperf python3 python3-pip python3-venv \
  cmake ninja-build ccache libffi-dev libssl-dev dfu-util libusb-1.0-0
```

Other distributions (Fedora, Arch, CentOS) have equivalent package lists in the
ESP-IDF setup guide:
<https://docs.espressif.com/projects/esp-idf/en/v5.5/esp32c6/get-started/linux-macos-setup.html>

CMake must be `>= 3.16` (the project's minimum).

### 2. Clone ESP-IDF at the 5.5 branch

```bash
mkdir -p ~/esp
cd ~/esp
git clone -b v5.5 --recursive https://github.com/espressif/esp-idf.git
cd ~/esp/esp-idf
git describe --tags        # expect something like v5.5.2 / v5.5.3
```

If the clone finished without submodules, fetch them:

```bash
git submodule update --init --recursive
```

Slow downloads from GitHub? Use Espressif's mirror for the tool archives:

```bash
export IDF_GITHUB_ASSETS="dl.espressif.com/github_assets"
```

### 3. Install the tools for the ESP32-C6

```bash
cd ~/esp/esp-idf
./install.sh esp32c6
```

This downloads the RISC-V toolchain, `esptool`, `cmake`/`ninja` if needed, and
creates the Python virtual environment `~/.espressif/python_env/idf5.5_py3.x_env`.
Only the ESP32-C6 target is installed - that is all this project needs.

Notes:

- Tools land in `~/.espressif`. To put them elsewhere, `export IDF_TOOLS_PATH=...`
  **before** running `install.sh` and keep it exported for every later command.
- `./install.sh all` installs every supported target (much larger download).
- Re-run `./install.sh esp32c6` after updating ESP-IDF.

### 4. Activate the environment in every new shell

```bash
. $HOME/esp/esp-idf/export.sh      # note the space after the dot
```

Optional alias, added once to `~/.bashrc`:

```bash
alias get_idf='. $HOME/esp/esp-idf/export.sh'
```

Then `get_idf` in any terminal. Do not source `export.sh` unconditionally from your
shell profile - it activates the IDF Python environment for every shell.

### 5. Verify

```bash
idf.py --version          # prints the ESP-IDF version, e.g. v5.5.3
idf.py --help
```

`idf.py` must be run from a project directory (or with `-C <dir>`); running it
outside a project prints a "not in a project directory" error, which is expected.

### 6. Build and deploy this project

```bash
cd /path/to/zigbee-gateway
idf.py set-target esp32c6
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

Full deploy steps (Wi-Fi provisioning, verification, alternative flash paths) are in
the README section **"Deploy To The Device (ESP-IDF)"**.

### 7. Serial port permission (Linux)

```bash
sudo usermod -aG dialout "$USER"     # log out and back in afterwards
ls /dev/ttyACM* /dev/ttyUSB*
```

### 8. The host tests need no ESP-IDF

`test/host` and `test/integration` build with plain CMake/CTest:

```bash
cmake -S test/host -B build-host && cmake --build build-host --parallel
ctest --test-dir build-host --output-on-failure
```

---

## B. ESP-IDF Installation Manager (GUI / CLI)

The official installer handles Python, the toolchain and multiple ESP-IDF versions
for you.

**Linux / macOS:**

```bash
curl -L https://dl.espressif.com/dl/eim/eim-cli-linux-x64 -o eim && chmod +x eim
./eim install -i v5.5 --idf-features=core,esptool --tools-features=cmake,ninja
```

**Windows:** download the installer from
<https://dl.espressif.com/dl/eim/eim-windows-x64.exe> and run it, or follow
<https://docs.espressif.com/projects/idf-im-ui/en/latest/>.

The manager writes an activation script (`export.sh` on POSIX, `export.ps1` /
`export.bat` on Windows) inside the chosen ESP-IDF directory - source it the same way
as in step A4.

Prerequisites it checks on Linux: `git`, `wget`, `flex`, `bison`, `gperf`, `ccache`,
`libffi-dev`, `libssl-dev`, `dfu-util`, `libusb-1.0-0`, and a Python with `venv`
support. The manager's own prerequisite page lists the supported Python versions as
3.10 through 3.15.

---

## C. Docker (reproducible, no local install)

This matches the CI image exactly:

```bash
docker run --rm -it --device=/dev/ttyACM0 \
  -v "$PWD":/project -w /project \
  espressif/idf:release-v5.5 \
  idf.py set-target esp32c6 build
```

Inside the container `idf.py` is already on `PATH`; no `export.sh` needed.

---

## Troubleshooting

| Symptom | Cause / fix |
|---|---|
| `ERROR: ESP-IDF Python virtual environment "~/.espressif/python_env/idf5.5_py3.14_env/bin/python" not found` | `install.sh` was never run (or failed) for this checkout. Run `./install.sh esp32c6` and re-source `export.sh`. |
| `idf.py: command not found` | `export.sh` was not sourced in this shell. Run `. $HOME/esp/esp-idf/export.sh`. |
| `Python X.Y is not supported` during `install.sh` | ESP-IDF v5.5 requires Python 3.9 or newer. Upgrade the system Python or point the install at another interpreter (`python3.12 ./install.sh esp32c6`). |
| `Could not open port /dev/ttyACM0: Permission denied` | Add your user to `dialout` and log in again (see A7). |
| `Failed to connect to ESP32-C6` when flashing | Hold `BOOT` while starting `idf.py flash`, check the cable is a data cable, and confirm the port with `ls /dev/ttyACM*`. |
| `CMake ... is too old` | `tools/idf_tools.py install cmake` installs a suitable CMake into `~/.espressif`. |
| `set-target` wiped my configuration | Expected: `idf.py set-target` regenerates `sdkconfig` from `sdkconfig.defaults`. Commit your defaults instead of editing `sdkconfig` by hand. |
