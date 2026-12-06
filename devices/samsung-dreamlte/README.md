# ztOS device layer: Samsung Galaxy S8 (SM-G950F, dreamlte)

Shared Exynos 8895 base lives in [devices/samsung-dream/](../samsung-dream/).
Only the Exynos **SM-G950F** (and likely G950FD/N) is supported; US Snapdragon
models (SM-G950U/U1/W) cannot use this port.

## Building

```sh
git clone https://github.com/proshiv85-byte/dream2lte-mainline third_party/dream2lte-mainline
git -C third_party/dream2lte-mainline checkout 01355fe5e10c2be963154aeddc28d20fef0e9e12

BUSYBOX=/path/to/static/aarch64/busybox \
    devices/samsung-dreamlte/kernel/build-boot.sh --dev-recovery
./installer/ztos build --target dreamlte
```

## Notes / Later
- **Rear camera (`S5K2L2` + `73C3` companion + `CSIS0`)**: Not ported yet.
  Requires porting the `73C3` SPI companion firmware loader, `s5k2l2` sensor
  driver from `third_party/vendor-kernel`, and adding `CSIS0` to
  `exynos8895.dtsi` / `exynos8895-csis`.
- **Front camera (`s5k3h1`)**: Works via `exynos8895-csis` (`/dev/video2`) with
  `s2mpb02` companion rails + `comp-reset-gpios` (`gpc1-1`) and `ztcamera`'s
  `SGRBG10P` backend.
- **Flashlight (`white:torch`)**: Driven via `s2mpb02` FLED I2C (`0x11` / `0x13`).
