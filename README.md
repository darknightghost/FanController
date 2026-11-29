# FanController
Fan controller of my equipment cabinet.

# IRC Frequency
| MCU | Frequency |
| ---- | ---- |
| Controller MCU | 45Hz |

# Fuse Selection

The 24 V input and each fan channel use 1808/2410 (Nano2) surface-mount fuse holders. Use time-lag (T) fuses for the fan channels; the main fuse is fast-acting (F) as listed. Select the values per build from the target fan model and verify the fan nameplate and startup current before production.

| Fan model | Fan type | Fan fuse, per channel | Main fuse, 24 V input | 24 V supply |
| --- | --- | --- | --- | --- |
| Delta AFB1224VHE | 4-wire PWM + FG, 24 V, 0.57 A | 1.5 A T (2 A T if nuisance) | 5 A F | 5 A / 120 W |
| Delta AFC1524DG | 4-wire PWM + FG, 24 V, 2.2 A | 3.15 A T (4 A T if nuisance) | 15 A F | 20 A / 480 W |

The AFC build's 15 A main fuse requires the 15 A-rated Nano2 holder (e.g. XFCN XF-154); the standard 10 A Nano2 holder suits the AFB build only.
