#!/usr/bin/env bash
# Build a USB-bootable OpenWrt image for OPPO CKB01 (SoftBank Air 5).
#
# Outputs (out/):
#   uImage-initramfs.itb    FIT initramfs (FAT boot file, RAM fallback included)
#   rootfs.tar.gz           full root filesystem for the AIR5ROOT ext4 partition
#   air5-ckb01-usb.img.gz   ready-to-write USB disk image (AIR5BOOT + AIR5ROOT)
#   usb-image-report.json   layout and verification report
#   SHA256SUMS              checksums of the generated artifacts
set -euo pipefail
umask 022
export FORCE_UNSAFE_CONFIGURE=1

cd "$(dirname "$0")"
OPENWRT_URL="${OPENWRT_URL:-https://github.com/baiyunquan/openwrt.git}"
PIN=980082901e8f52c097d6a5c37e755010f2e46a4e
NSS_FEED='src-git nss https://github.com/JuliusBairaktaris/nss-packages.git^1f60d7e9409930bbd298eae1831c5b76d21eb1d2'
JOBS="${JOBS:-$(nproc)}"
MAKE_USB_IMAGE="${MAKE_USB_IMAGE:-1}"

RELEASE_VERSION="${CKB01_RELEASE:-$(cat VERSION)}"
case "$RELEASE_VERSION" in
  *[!A-Za-z0-9._+-]*|'')
    echo "ERROR: bad RELEASE_VERSION '$RELEASE_VERSION'" >&2; exit 1 ;;
esac
BUILD_DATE="$(date -u +%Y-%m-%d)"

# The pinned repository workflow predates the USB image packager. On GitHub
# runners, install any missing host tools it does not list instead of failing.
if [ "${GITHUB_ACTIONS:-}" = true ] && command -v apt-get >/dev/null 2>&1; then
  need_pkgs=""
  check_pkg() {
    command -v "$1" >/dev/null 2>&1 || need_pkgs="$need_pkgs $2"
  }
  check_pkg git git
  check_pkg python3 python3
  check_pkg tar tar
  check_pkg gzip gzip
  check_pkg make build-essential
  check_pkg bzip2 bzip2
  check_pkg xz xz-utils
  check_pkg file file
  check_pkg hexdump bsdextrautils
  check_pkg cpio cpio
  check_pkg mkimage u-boot-tools
  check_pkg dtc device-tree-compiler
  check_pkg zstd zstd
  if [ "$MAKE_USB_IMAGE" = 1 ]; then
    check_pkg sfdisk fdisk
    check_pkg mkfs.fat dosfstools
    check_pkg fsck.fat dosfstools
    check_pkg mcopy mtools
    check_pkg mkfs.ext4 e2fsprogs
    check_pkg e2fsck e2fsprogs
    check_pkg debugfs e2fsprogs
    check_pkg fakeroot fakeroot
  fi
  if [ -n "$need_pkgs" ]; then
    need_pkgs=$(printf '%s\n' $need_pkgs | sort -u | tr '\n' ' ')
    echo "Installing missing build tools: $need_pkgs"
    if [ "$(id -u)" -eq 0 ]; then
      apt-get update
      # shellcheck disable=SC2086
      apt-get install -y --no-install-recommends $need_pkgs
    else
      sudo apt-get update
      # shellcheck disable=SC2086
      sudo apt-get install -y --no-install-recommends $need_pkgs
    fi
  fi
fi

for cmd in git python3 tar gzip make; do
  command -v "$cmd" >/dev/null 2>&1 || {
    echo "ERROR: required tool '$cmd' not found in PATH" >&2
    exit 1
  }
done
if [ "$MAKE_USB_IMAGE" = 1 ]; then
  for cmd in sfdisk mkfs.fat fsck.fat mcopy mkfs.ext4 e2fsck debugfs fakeroot; do
    command -v "$cmd" >/dev/null 2>&1 || {
      echo "ERROR: required USB image tool '$cmd' not found in PATH" >&2
      exit 1
    }
  done
fi

# 1. OpenWrt tree: baiyunquan's 6.18 NSS + Wi-Fi stack at the pinned commit.
if [ ! -d openwrt/.git ]; then
  if [ -d openwrt ]; then
    # The CI cache restores openwrt/dl and openwrt/.ccache before this
    # script runs, leaving a non-empty directory without a repository.
    git -C openwrt init -q
    git -C openwrt remote add origin "$OPENWRT_URL"
  else
    git clone --filter=blob:none "$OPENWRT_URL" openwrt
  fi
fi
git -C openwrt fetch --depth=1 --filter=blob:none origin "$PIN"
git -C openwrt checkout -q --detach --force "$PIN"
git -C openwrt reset -q --hard "$PIN"

# 1b. Feeds: the video feed is deliberately omitted (unused Qt5/Qt6
# dependencies break Kconfig). The NSS feed supplies nss-firmware.
if [ ! -f openwrt/feeds.conf ]; then
  cp openwrt/feeds.conf.default openwrt/feeds.conf
fi
if [ -d openwrt/feeds ]; then
  rm -rf openwrt/feeds
fi
sed -i -E '/^src-[^[:space:]]+[[:space:]]+video[[:space:]]/d' openwrt/feeds.conf
sed -i -E '/^src-[^[:space:]]+[[:space:]]+nss[[:space:]]/d' openwrt/feeds.conf
printf '%s\n' "$NSS_FEED" >> openwrt/feeds.conf
( cd openwrt && ./scripts/feeds update -a && ./scripts/feeds install -a )

# 2. Reset files touched by patches, then apply the CKB01 feature series.
git -C openwrt checkout -q "$PIN" -- \
  target/linux/qualcommax/image/ipq807x.mk \
  target/linux/qualcommax/ipq807x/base-files/etc/board.d/02_network \
  target/linux/qualcommax/ipq807x/config-default \
  target/linux/generic/other-files/init \
  package/kernel/nss-wifi-drv/src/nss_drv.h \
  package/kernel/nss-wifi-drv/src/nss_redir.c \
  package/kernel/nss-wifi-drv/src/nss_flow.c
rm -f openwrt/target/linux/qualcommax/dts/ipq8072-ckb01.dts
rm -f \
  openwrt/target/linux/qualcommax/patches-6.18/950-ckb01-sdx55-mhi.patch \
  openwrt/target/linux/qualcommax/patches-6.18/951-ckb01-mhi-diagnostics.patch

git -C openwrt apply "$PWD/patches/0001-qualcommax-add-oppo-ckb01.patch"
patch -p1 -d openwrt --batch --forward < "$PWD/patches/0002-generic-initramfs-usb-root.patch"
patch -p1 -d openwrt --batch --forward < "$PWD/patches/0003-nss-wifi-drv-rmnet-redir.patch"
cp patches/950-ckb01-sdx55-mhi.patch \
  openwrt/target/linux/qualcommax/patches-6.18/950-ckb01-sdx55-mhi.patch
cp patches/951-ckb01-mhi-diagnostics.patch \
  openwrt/target/linux/qualcommax/patches-6.18/951-ckb01-mhi-diagnostics.patch

# Background CAC/radar detection for the offloaded NSS Wi-Fi stack.
# The cfg80211/mac80211 update must precede the nss-wifi series, while the
# ath11k change is applied after it so its vdev/channel paths match the
# offload hooks. hostapd keeps background radar for widths up to 80 MHz.
rm -f \
  openwrt/package/kernel/mac80211/patches/subsys/611-ckb01-cfg80211-mac80211-background-cac.patch \
  openwrt/package/kernel/mac80211/patches/nss-wifi/919-ckb01-ath11k-background-radar.patch \
  openwrt/package/network/services/hostapd/patches/964-AP-use-background-radar-only-up-to-80-MHz.patch
cp patches/611-ckb01-cfg80211-mac80211-background-cac.patch \
  openwrt/package/kernel/mac80211/patches/subsys/611-ckb01-cfg80211-mac80211-background-cac.patch
cp patches/919-ckb01-ath11k-background-radar.patch \
  openwrt/package/kernel/mac80211/patches/nss-wifi/919-ckb01-ath11k-background-radar.patch
cp patches/964-AP-use-background-radar-only-up-to-80-MHz.patch \
  openwrt/package/network/services/hostapd/patches/964-AP-use-background-radar-only-up-to-80-MHz.patch

# 3. Local packages and overlay.
for pkg in ckb01-modem ckb01-oem-tools luci-app-ckb01-modem; do
  rm -rf "openwrt/package/$pkg"
  cp -r "package/$pkg" "openwrt/package/$pkg"
done
rm -rf openwrt/files
cp -r files openwrt/files
# Legacy lint placeholders live in the repository only; never stage them into
# the image overlay (the CKB01 USB-root flow replaces all of these scripts).
for legacy in \
  etc/preinit \
  lib/preinit/06_ckb01_hb \
  lib/preinit/82_config_generate \
  etc/init.d/ckb01-apps \
  etc/init.d/ckb01-autosave \
  etc/init.d/ckb01-settings \
  usr/sbin/ckb01-save \
  usr/sbin/ckb01-autosaved \
  usr/sbin/ckb01-hb-start; do
  rm -f "openwrt/files/$legacy"
done

# Stamp release provenance into the staged rootfs.
if [ "${CKB01_RELEASE_OFFICIAL:-0}" = "1" ]; then
  STAMP_KIND="release build"
else
  STAMP_KIND="candidate, unreleased build"
fi
sed -i "1s|.*|CKB01 OpenWrt USB release ${RELEASE_VERSION} (${STAMP_KIND})|" \
  openwrt/files/etc/ckb01-release
sed -i "2s|.*|Built: ${BUILD_DATE} (baiyunquan/openwrt @ ${PIN})|" \
  openwrt/files/etc/ckb01-release
mkdir -p openwrt/files/usr/share/ckb01-system
printf '%s-%s-%s\n' "$RELEASE_VERSION" "$BUILD_DATE" "${PIN:0:12}" \
  > openwrt/files/usr/share/ckb01-system/build-id
echo "stamped release: $(head -n1 openwrt/files/etc/ckb01-release)"

# 4. Configure and build.
cp config.seed openwrt/.config
make -C openwrt defconfig
# The custom NSS feed is only needed to build the selected nss-firmware
# package; do not bundle every feed package into the image.
sed -i 's/^CONFIG_FEED_nss=.*/# CONFIG_FEED_nss is not set/' openwrt/.config

required="luci luci-app-firewall luci-proto-wireguard luci-app-ckb01-modem \
  ckb01-modem ckb01-oem-tools uhttpd ca-bundle \
  kmod-mhi-pci-generic kmod-mhi-net kmod-mhi-wwan-ctrl kmod-qrtr-mhi kmod-rmnet \
  kmod-nss-wifi-drv kmod-ath11k-ahb ath11k-firmware-ipq8074 wpad-basic-mbedtls \
  kmod-usb3 kmod-usb-dwc3 kmod-usb-dwc3-qcom kmod-usb-storage kmod-usb-storage-uas \
  kmod-fs-ext4 kmod-fs-vfat e2fsprogs resize2fs sfdisk partx-utils blkid \
  adb coreutils-timeout uboot-envtools \
  kmod-tun kmod-wireguard wireguard-tools openvpn-mbedtls kmod-zram zram-swap curl"
missing=""
for pkg in $required; do
  grep -q "^CONFIG_PACKAGE_${pkg}=y" openwrt/.config || missing="$missing $pkg"
done
grep -q '^CONFIG_PACKAGE_nss-firmware.*=y' openwrt/.config || missing="$missing nss-firmware"
grep -q '^CONFIG_ATH11K_NSS_WIFI=y' openwrt/.config || missing="$missing ATH11K_NSS_WIFI"
grep -q '^CONFIG_NSS_FIRMWARE_VERSION_12_5=y' openwrt/.config || missing="$missing NSS_FIRMWARE_VERSION_12_5"
if [ -n "$missing" ]; then
  echo "ERROR: required config symbols missing after defconfig:$missing" >&2
  exit 1
fi

make -C openwrt download -j"$JOBS"
make -C openwrt -j"$JOBS"

# 5. Collect build outputs and package the USB disk image.
rm -rf out
mkdir -p out

shopt -s nullglob
fits=(openwrt/bin/targets/qualcommax/ipq807x/*oppo_ckb01*initramfs*uImage.itb)
rootfs_tars=(openwrt/bin/targets/qualcommax/ipq807x/*oppo_ckb01*rootfs.tar.gz openwrt/bin/targets/qualcommax/ipq807x/openwrt-qualcommax-ipq807x-rootfs.tar.gz)
shopt -u nullglob
[ "${#fits[@]}" -eq 1 ] || {
  echo "ERROR: expected one CKB01 initramfs FIT, found ${#fits[@]}: ${fits[*]:-none}" >&2
  exit 1
}
cp "${fits[0]}" out/uImage-initramfs.itb

rootfs_tar=""
for f in "${rootfs_tars[@]}"; do
  if [ -s "$f" ]; then rootfs_tar="$f"; break; fi
done
[ -n "$rootfs_tar" ] || { echo "ERROR: no rootfs.tar.gz produced" >&2; exit 1; }
cp "$rootfs_tar" out/rootfs.tar.gz
cp openwrt/files/etc/ckb01-release out/ckb01-release.txt

if [ "$MAKE_USB_IMAGE" = 1 ]; then
  python3 tools/ckb01-usb-image.py out/uImage-initramfs.itb \
    --rootfs out/rootfs.tar.gz --output out
  # Keep the artifact compact; the gzip contains the verified raw image.
  rm -f out/air5-ckb01-usb.img
fi

( cd out && sha256sum $(find . -maxdepth 1 -type f ! -name SHA256SUMS -printf '%f\n' | sort) > SHA256SUMS )
cat out/SHA256SUMS
ls -la out/
