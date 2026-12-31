# Getting started with Centurion

This tutorial is for people who use Centurion for the first time. It leads from the installation to your first scene and takes about 30 minutes. Every page is described in full in the [handbook](HANDBOOK.md). Türkçe: [TUTORIAL_TR.md](TUTORIAL_TR.md)

**Three rules before you start**

1. Change one setting at a time and try the result.
2. Do not apply anything at boot until you know that it is stable.
3. If something goes wrong, run `centurion-safe-mode` in a terminal. It puts the settings back to safe values.

## 1. Install

1. Download the package for your distribution from the [releases page](https://github.com/arabcian/centurion/releases). The release notes have the command. For Gentoo and other distributions, follow the [README](../README.md#install).
2. Log out and in again.
3. Start **Centurion** from the application menu.

Centurion runs in the system tray. Closing the window does not end it; **Quit** in the tray menu does.

## 2. The setup wizard

It starts when the window opens for the first time. Every step can be skipped. Three are enough for a start:

| Step | What to do |
|---|---|
| **Your machine** | Check that your model is recognised. |
| **Boot services** | Tick `centurion-boot-guard` only, and run the command shown in a terminal. It pauses automatic settings after a boot that ended in a crash. |
| **Backups** | Press **Back up the configuration now**. |

End with **Finish**. **Setup wizard…** on Overview opens it again.

## 3. Find your way

The bar at the top shows only the pages your computer supports. Point at an icon to see its name.

| Page | For |
|---|---|
| **Overview** | Temperatures, fans, power profile and battery |
| **Scenes** | Several settings under one name, applied together |
| **Firmware** | Power limits of the processor and the graphics card |
| **Ryzen / Intel, NVIDIA / AMD GPU** | Undervolting and curves (advanced) |
| **Optimize** | Settings of the Linux kernel and the system |
| **Lighting** | Keyboard lights |
| **Health** | Diagnostics, tests and backups |

The window starts **Locked**. You can look at everything; to write new hardware or kernel values, press the lock key and enter your PIN.

## 4. A safe first setting: the power profile

1. Open **Overview**.
2. Check that temperatures and fan speeds are shown.
3. Choose a power profile. It applies at once.

| Profile | Good for |
|---|---|
| **Quiet** | Office work, little fan noise |
| **Balanced** | Everyday use |
| **Performance** | Games and heavy work |
| **Custom** | Setting power limits and the fan curve yourself |

Leave the fans on **Auto** for now.

## 5. Your first scene

A scene keeps several settings of the computer under one name. A "Gaming" scene can, for example, apply the performance profile and the keyboard lights together.

1. Create a new scene on the **Scenes** page and name it.
2. Press **Capture current**.
3. Set the rows you want to change and leave the others as they are.
4. Press **Save**, then **Apply**.

To use different scenes on AC and on battery, make two and tick **Switch scenes with the power source**. The tray menu has your scenes too.

## 6. Tune the system

The easiest way is to let Centurion work out a proposal.

1. Open **Optimize → Autotune** and choose a goal.
2. Press **Work out a proposal**. This only reads.
3. Look through the changes and their reasons. Leave out what you do not want.
4. Press **Apply**.
5. Risky settings are tried for 20 seconds. Press **Keep** if picture, sound and mouse are fine. Otherwise the old values return.

**Undo last change** takes one step back, **Back to stock** takes everything back. If a setting could not be applied, **Show why** gives the reason.

## 7. Keyboard lights

1. Open **Lighting**.
2. Choose a profile, select keys and colour them with **Paint selection**.
3. Press **Apply to profile**.

Moving effects that follow sound or the screen are under **Live effects**.

## 8. Keep an eye on the computer

**Health → System Overview** has one card per area: green is fine, yellow is worth watching, red needs attention, grey has no data. After a change, look at **Events & Alerts** for new errors.

## 9. Undervolting: optional and advanced

An undervolt can lower temperature and noise. One that goes too far can freeze the computer. Use Centurion for a few days first, and save your work before every try.

1. Start with a small step. On NVIDIA cards, **Undervolt planner…** proposes a starting point.
2. Press **Apply** and run the test in **Health → Curve Stability**.
3. If it passes, use the computer normally for some days, then save the profile.
4. If it freezes or shows errors, go back to a smaller value.

A passed test is evidence, not a guarantee. Leave the BIOS memory timings alone at this stage; a wrong value can keep the computer from starting.

## 10. When something goes wrong

| What happens | What to do |
|---|---|
| Odd behaviour after tuning | **Optimize → Back to stock** |
| You do not know the cause | `centurion-safe-mode` in a terminal, or **Emergency safe mode…** in the tray |
| Broken picture after an NVIDIA curve | **Reset All** on the NVIDIA page, or `sudo nvcurve reset-all` |
| A crash while starting | The boot guard pauses the presets. Correct the setting, then press **Resume boot presets** on Overview |
| A page or a control is missing | Your hardware or kernel does not report it. See the [requirements](../README.md#requirements) |

`centurion-safe-mode` does not switch off boot services. What they apply comes back after a restart.

If the problem stays, [open a test report](https://github.com/arabcian/centurion/issues/new?template=test-report.yml). **Health → System Overview → Create diagnostic report…** collects what is needed; look through the file before you share it.
