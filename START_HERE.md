# Start here — ArtemisSDR-NXT quick start

This guide takes you from download to your first contact. It assumes Windows 10
or 11 and a SunSDR2 DX or ANAN-7000DLE on your home network.

## Step 1 — Install

1. Download the latest installer from the
   [Releases page](https://github.com/kk68/ArtemisSDR-NXT/releases/latest).
   Pick the **CPU** installer unless you have an NVIDIA GPU and want GPU speech
   recognition for Copy Assist.
2. Run it. ArtemisSDR-NXT installs for your user account, alongside any
   AetherSDR install, and adds a Start-menu shortcut.

## Step 2 — First launch

- Close ExpertSDR, Thetis or any other program connected to the radio — the
  radio allows one client at a time.
- Start ArtemisSDR-NXT.
- If you used **AetherSunSDR** before, your settings (radios, TX profiles,
  calibration, layouts, VST racks) are copied over automatically on this first
  launch. Your AetherSunSDR settings are left untouched.
- Help → **Getting Started…** inside the app walks through the main screen.

## Step 3 — Connect the radio

Open the connection panel (*Settings → Connect to Radio…*).

- **Automatic discovery:** radios on the same network appear in the list within
  a few seconds. Select yours and connect.
- **Connect by IP:** if the radio doesn't appear (VPN, routed subnet, or a switch
  that drops broadcasts), enter its IP address and use **Connect by IP**.
- **SunSDR2 DX** uses UDP port 50001 for control; make sure Windows Firewall
  allows ArtemisSDR-NXT.

Once connected you should see the panadapter and waterfall move and the
S-meter respond.

## Step 4 — Audio

1. Turn on **PC Audio** in the title bar.
2. In *Settings → Radio Setup… → Audio*, choose your speaker/headphone output
   and microphone input.
3. For digital modes (WSJT-X, fldigi, JS8Call), enable **CAT** or **TCI** from
   the applet buttons, or use rigctld — see Help → *Configuring Data Modes*.

## Step 5 — First transmit (dummy load!)

1. Connect a **dummy load** and an **external wattmeter**.
2. Set **RF Power** low (about 10–25 W).
3. Press **TUNE** and compare the wattmeter with the on-screen power meter.
4. Release TUNE, then try **MOX** with your microphone and check the ALC and
   compression meters.
5. Repeat on each band before operating on the air.

If the power reading is off, recalibrate in *Settings → Radio Setup* before going
on the air.

## Need help?

- In the app: **Help → File an Issue** opens a pre-filled issue in your browser.
- Online: https://github.com/kk68/ArtemisSDR-NXT/issues — attach the log file
  from the session (Help → Support & Diagnostics shows where logs are).
- More detail: [README](README.md) · [TECHNICAL.md](TECHNICAL.md) ·
  [SUPPORT.md](SUPPORT.md)

73 and enjoy!
