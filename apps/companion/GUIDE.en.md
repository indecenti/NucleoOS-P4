# Control Panel for Companion

## What it is for

Turns the board into a control surface for **Bitfocus Companion**: the buttons you drew in Companion appear on the screen with their images, colours and text, and every touch goes back to Companion as a press and a release. It all goes over Wi-Fi: no cable, and nothing more to install on the computer.

It needs **Companion 3.5 or later**, on Windows, Linux or Mac, on the same network as the board.

## The first time

1. Open the app. On the right are the Companions **found on your network**: touch one.
2. If the list is empty, touch the field on the left and type the address of the computer, for example `192.168.1.20`. The port is 16623; if you changed it, type `192.168.1.20:port`.
3. Choose how many **keys** you want, from 4 × 2 to 10 × 5. A normal Companion page is 8 × 4.
4. **Save and connect**. In Companion the panel is listed among the surfaces as **NucleoOS P4**.

The address is remembered: next time the panel connects by itself.

## The bar at the top

- **Green light, Live**: every touch reaches Companion.
- **Yellow**: connecting.
- **Red**: connection lost. The bar says why and when it will retry; **Retry now** does not wait.
- **‹ ›** change page, from Companion 4.3. Allow it in Companion, in the settings of the surface.
- The **gear** opens the settings.

When the connection drops the keys stay visible but dimmed, and touches are not sent: they are never kept for later.

## Key look

- **Companion images**: exactly as you drew them.
- **Text only**: text and colour drawn by the board. Sharper, and much lighter on a weak Wi-Fi.

## PIN lock

If the surface is protected by a PIN in Companion, a keypad appears.

## Keyboard and mouse

- **Arrows** choose the key. **Enter** or **Space** press it for as long as you hold them.
- **Tab** moves from the grid to the bar. **PgUp PgDn** change page.
- **Digits** type the PIN.
- **Esc** goes back; twice to leave the panel.
- The mouse does what a finger does.

## If something is wrong

- **Companion does not answer**: check the address, that Companion is running, and that the computer's firewall lets port 16623 through.
- **Companion only accepts encrypted connections**: this version does not use them. Allow unencrypted ones in Companion.
- **The screen turns off**: set the screen timeout to *never* in Settings if the board is a fixed panel.
- The connection is not encrypted: use it on your own network, not on public Wi-Fi.

Bitfocus Companion is a project of Bitfocus AS. This app is independent.
