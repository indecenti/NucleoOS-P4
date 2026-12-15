# ARCADIA Band

## What it is for

The big control surface for the **ARCADIA 32** band: several ESP32 boards playing the same song as the Studio (the leader, on the LilyGO VGA32). The P4 joins the session as a board that controls and shows, with views modelled on Ableton Live's Session and Mixer.

The P4 has no ESP-NOW: it talks **UDP on port 8770** of the home network. The ARCADIA 32 **ESP-NOW ↔ UDP bridge** connects the home network to the boards.

## Top, the transport

- **–  BPM  +** changes the tempo by 5 BPM (hold to repeat).
- The four squares are the beats of the bar, from the band's clock.
- **▶** plays, **■** stops.
- **Scene, Row, Pattern**: where the Studio is. **CPU**: how hard the Studio works.
- **Boards**: how many boards are in the band (the P4 included). The dot is green when the P4 is locked to the clock. A touch opens the Network view.

At the bottom pick the view: **SESSION**, **MIXER**, **DEVICE**, **MAGIC**, **NETWORK**. On the right you see the last thing you did, or the state of the band.

## SESSION

- One column per track, one row per scene. **Touch a clip** to launch it on that track: its triangle turns green while it plays, the bar at the bottom shows where it is in the pattern.
- Clips appear once their scene has played at least once: the P4 does not get the whole song, it learns which pattern each scene has. An empty slot means "not known yet".
- Under the clips, the **small square** stops the track; **Stop clips** stops them all.
- The **yellow numbered** buttons are the track activators: yellow, the track plays; grey, it is muted.
- On the right, the **scenes**: a touch launches the whole row (orange triangle while it waits for the bar). **↑ ↓** change page; the page follows the song by itself.
- A dot in a track header means another board plays that track.

## MIXER

- For each track the volume **fader** (drag it up and down: it moves from where it is, it does not jump under your finger), the value in **dB**, the **meter** and the activator.
- **Master** on the right: the overall volume. Its meter shows the track peak (the Studio does not send the mix level).

## DEVICE

Like Live's device chain: one panel for each board of the band, with the controls that board publishes (the Studio: volume, tempo, swing, filter, echo, pad, play, metronome; the Cardputer: volume, mute, vocoder...). **Knobs** turn as you drag your finger up and down, **switches** toggle with a touch, **choices** step to the next option. The value reaches the board at once and the board sends it back: every interface of the band shows the same.

Boards send their controls a few seconds after joining the band.

## MAGIC

The XY pad: drag your finger. Left and right is the **filter**, up is more **echo**. Lifting the finger turns the effect off; with **Hold** it stays where you left it.

## NETWORK

- Left, the **boards in the session**: a green dot means locked to the clock; the tags say who keeps the **clock** and which board is the audio **output**.
- Right, the **choices** for the whole band: who keeps the clock (**Automatic** = the oldest board), which board is the audio output and how the band plays.
- **Group**: several bands on the same network without disturbing each other. Every board of a band uses the same group (usually 0).
- At the bottom the packet counters: if **rx** does not grow, nothing reaches the P4 (Wi-Fi, bridge, group).

## Language

Italian or English, following the NucleoOS language (Settings).

## Keyboard

- **Space**: play / stop. **+** and **–**: tempo. **1** … **0**: mute tracks 1 to 10.
- **S** Session, **M** Mixer, **D** Device, **G** Magic, **R** Network. **PgUp PgDn**: scene page.
- **Arrows** and **Tab** move the selection, **Enter** activates it, **Esc** goes back to Session (then exits). On a fader, up and down change the volume; on the pad, when it is on, the arrows move the point.

## If something is wrong

- **No network**: the P4 is not on Wi-Fi.
- **Waiting for the Studio**: no Studio is sending its state. Check that the Studio is in *Band in rete*, that the bridge is on and that the group matches.
- **The Studio went quiet**: nothing from the Studio for 3 seconds; the app shows the last state it got.
