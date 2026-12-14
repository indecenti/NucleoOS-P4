# ARCADIA Band

## What it is for

The big control surface for the **ARCADIA 32** band: several ESP32 boards playing the same song as the Studio (the leader, on the LilyGO VGA32). The P4 joins the session as a board that controls and shows: it sees what the Studio is playing and drives it by touch, like a Session view.

The P4 has no ESP-NOW: it talks **UDP on port 8770** of the home network. The ARCADIA 32 **ESP-NOW ↔ UDP bridge** connects the home network to the boards.

## The screen

- **Top, the transport**: **–** and **+** change the tempo by 5 BPM (hold to repeat); the four squares are the beats of the bar, from the band's clock; **▶** plays, **■** stops; then the Studio's scene, row and pattern, the Studio's CPU, and **Band**.
- **Tracks**: one column per track, with its colour on top and its level. **Touch the column** to mute or unmute the track: the button at the bottom is yellow while the track plays, grey when muted. The dot in the top-right corner means another board plays that track.
- **Scenes**, on the right: touch a row to launch it. The triangle turns orange while it waits for the bar, green when it plays. The **↑ ↓** arrows change page (8 scenes a page); the page follows the song by itself.
- **Magic**, the XY pad: drag your finger. Left and right is the **filter**, up is more **echo**. Lifting the finger turns the effect off; with **Hold** it stays where you left it.

## The Band page

Touch **Band** at the top right.

- Left, the **boards in the session**: a green dot means locked to the clock; the tags say who keeps the **clock** and which board is the audio **output**.
- Right, the **choices** for the whole band: who keeps the clock (**Automatic** = the oldest board), which board is the audio output, and how the band plays (**every board its own tracks** or **one output plays everything**, which needs an output chosen).
- **Group**: several bands on the same network without disturbing each other. Every board of a band uses the same group (usually 0).
- At the bottom the packet counters: if **rx** does not grow, nothing reaches the P4 (Wi-Fi, bridge, group).

## Keyboard

- **Space**: play / stop. **+** and **–**: tempo. **1** … **0**: mute tracks 1 to 10.
- **B**: Band page. **PgUp PgDn**: scene page.
- **Arrows** and **Tab** move the selection, **Enter** activates it, **Esc** goes back. On the pad, when it is on, the arrows move the point.

## If something is wrong

- **No network**: the P4 is not on Wi-Fi.
- **Waiting for the Studio**: no Studio is sending its state. Check that the Studio is in *Band in rete*, that the bridge is on and that the group matches.
- **The Studio went quiet**: nothing from the Studio for 3 seconds; the app shows the last state it got.
