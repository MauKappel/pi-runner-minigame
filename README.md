# Raspberry Pi Zero Minigame

Collect coins and avoid hitting obstacles across three lanes, tested on a Raspberry Pi Zero 1.3 with a [Waveshare OLED HAT](https://www.waveshare.com/1.3inch-oled-hat.htm) (128 × 64, SH1106).

## Build and run

There are two versions, a pygame and a C version. Both are executable on PCs and Pi but only the C version is fast enough for the Pi. 

Enable SPI for the HAT ([follow the wiki by Waveshare](https://www.waveshare.com/wiki/1.3inch_OLED_HAT)) and install the SDL2 development libraries.

```sh
sudo apt install libsdl2-dev
make
./game-c
```

Press **Up** to start or restart. During play, use **Left** and **Right** to switch lanes, **Up** to jump, and **Down**/**Enter** to duck.

## Screenshot

<p align="center">
  <img src="screenshot.png" alt="Gameplay showing a coin above a ramp and two obstacles in the right lane">
</p>
