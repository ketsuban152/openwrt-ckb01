#!/usr/bin/env python3
"""Repository-level checks for the CKB01 USB feature set."""
import hashlib
import json
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]


def read(rel):
    return (REPO / rel).read_text(encoding="utf-8")


class TestBoardPatch(unittest.TestCase):
    def setUp(self):
        self.patch = read("patches/0001-qualcommax-add-oppo-ckb01.patch")

    def test_soc_and_nss_dtsi_includes(self):
        self.assertIn('#include "ipq8074-512m.dtsi"', self.patch)
        self.assertIn('#include "ipq8074-nss.dtsi"', self.patch)
        self.assertIn('#include "pmp8074.dtsi"', self.patch)

    def test_art_and_calibration_variant(self):
        self.assertIn('label = "0:ART"', self.patch)
        self.assertIn('qcom,ath11k-calibration-variant = "OPPO-CKB01"', self.patch)
        self.assertIn('qcom,board-id = <8 0>', self.patch)

    def test_pcie_gicv2m_and_base_hardware(self):
        self.assertIn('ckb01_msi: v2m@0', self.patch)
        self.assertIn('msi-parent = <&ckb01_msi>', self.patch)
        self.assertIn('perst-gpios = <&tlmm 58 GPIO_ACTIVE_LOW>', self.patch)
        self.assertIn('pci17cb,0306', self.patch)

    def test_memory_node(self):
        self.assertIn('memory@40000000 {', self.patch)
        self.assertIn('reg = <0 0x40000000 0 0x20000000>;', self.patch)

    def test_profile_and_led_map(self):
        self.assertIn('define Device/oppo_ckb01', self.patch)
        self.assertIn('DEVICE_DTS_CONFIG := config@1', self.patch)
        self.assertIn('DEVICE_DTS_DELIMITER := @', self.patch)
        self.assertNotIn('config@hk09', self.patch)
        self.assertIn('ckb01-modem ckb01-oem-tools luci-app-ckb01-modem', self.patch)
        self.assertIn('label = "green:wlan"', self.patch)
        self.assertIn('label = "red:mobile"', self.patch)


class TestKernelAndNssPatches(unittest.TestCase):
    def test_mhi_patch(self):
        s = read("patches/950-ckb01-sdx55-mhi.patch")
        self.assertIn("ckb01_sdx55_channels", s)
        self.assertIn("no_auto_recovery", s)
        self.assertIn("self_boot", s)
        self.assertIn("MHI_CHANNEL_CONFIG_UL(46, \"IP_SW0\"", s)

    def test_mhi_diagnostics_patch(self):
        s = read("patches/951-ckb01-mhi-diagnostics.patch")
        self.assertIn("ckb01_diag.c", s)
        self.assertIn("ckb01_poll", s)
        self.assertIn("drivers/pci/controller/dwc/pcie-ckb01-msi.h", s)
        self.assertIn("drivers/net/wwan/mhi_wwan_ctrl.c", s)
        build = read("build.sh")
        self.assertIn("patches/951-ckb01-mhi-diagnostics.patch", build)
        self.assertIn("951-ckb01-mhi-diagnostics.patch", build.split("cp patches/951")[1])

    def test_usb_root_pivot(self):
        s = read("patches/0002-generic-initramfs-usb-root.patch")
        self.assertIn("AIR5ROOT", s)
        self.assertIn("switch_root", s)
        self.assertIn("ckb01-system.conf", s)

    def test_nss_rmnet_redir(self):
        s = read("patches/0003-nss-wifi-drv-rmnet-redir.patch")
        self.assertIn("nss_redir_is_rmnet", s)
        self.assertIn('!strcmp(dev->rtnl_link_ops->kind, "rmnet")', s)
        self.assertIn("disable", s.lower())


class TestOverlay(unittest.TestCase):
    def test_board_data(self):
        data = (REPO / "files/lib/firmware/ath11k/IPQ8074/hw2.0/board-2.bin").read_bytes()
        self.assertTrue(data.startswith(b"QCA-ATH11K-BOARD\0"))
        self.assertEqual(
            hashlib.sha256(data).hexdigest(),
            "d53ce59c18ccc20b83f485aa7328ab1b07e837f724642da7a2bd31c574c8de16")

    def test_nss_wifi_defaults(self):
        s = read("files/etc/config/nss-wifi")
        self.assertIn("offload '1'", s)
        self.assertIn("firmware '12.5'", s)
        self.assertIn("pool_size=10240", s)

    def test_japan_wifi_and_background_radar(self):
        s = read("files/lib/functions/ckb01-wifi.sh")
        self.assertIn("set wireless.$radio.country='JP'", s)
        self.assertIn("set wireless.$radio.background_radar='$radar'", s)
        self.assertIn("ckb01_wifi_5g_160", s)
        self.assertIn(r"HE160\/5GHz", s)
        self.assertIn("for channel in 36; do", s)
        self.assertNotIn("for channel in 149 36; do", s)
        self.assertIn("channel=100; htmode=HE160; radar=0", s)
        self.assertIn("htmode=HE80; radar=0", s)
        self.assertIn("iw reg set JP", read("files/usr/sbin/ckb01-wifi-setup"))

    def test_background_cac_kernel_patches(self):
        cfg = read("patches/611-ckb01-cfg80211-mac80211-background-cac.patch")
        self.assertIn("cfg80211_background_cac_done", cfg)
        self.assertIn("background_radar_hit", cfg)
        self.assertIn("EXPORT_SYMBOL(cfg80211_background_cac_done)", cfg)
        ath = read("patches/919-ckb01-ath11k-background-radar.patch")
        self.assertIn("ath11k_mac_op_set_radar_background", ath)
        self.assertIn("NL80211_EXT_FEATURE_RADAR_BACKGROUND", ath)
        self.assertIn("ATH11K_DFS_REG_MKK", ath)
        self.assertIn("cfg80211_chandef_get_width(chandef) > 80", ath)
        self.assertNotIn("green_ap", ath)

    def test_hostapd_background_radar_width_guard(self):
        s = read("patches/964-AP-use-background-radar-only-up-to-80-MHz.patch")
        self.assertIn("hostapd_get_oper_chwidth(iface->conf) > CONF_OPER_CHWIDTH_80MHZ",
                      s)
        self.assertIn("return false;", s)

    def test_calibration_and_network_defaults(self):
        s = read("files/lib/functions/ckb01-wifi.sh")
        self.assertIn("ckb01_caldata_extract", s)
        self.assertIn("0:ART", s)
        n = read("files/etc/uci-defaults/99-ckb01-network")
        self.assertIn("network.cellular.proto='ckb01_qmi'", n)
        self.assertIn("flow_offloading_hw", n)

    def test_lte_cell_lock_in_limited_service(self):
        src = read("package/ckb01-modem/src/lte_cell.c")
        self.assertIn("static json_object *measure_lte", src)
        self.assertIn("cell_serving() is unavailable", src)
        self.assertIn("valid_plmn(argv[3])", src)
        self.assertIn("lte-lock PCI ARFCN [PLMN]",
                      read("package/ckb01-modem/src/main.c"))

    def test_luci_nr_scan_decodes_incremental_network_list(self):
        src = read("package/ckb01-modem/src/cell.c")
        self.assertIn("add32(q, 0x11, 0);", src)
        self.assertIn("add8(q, 0x19, 1);", src)
        self.assertIn("qmi_message_get_raw_tlv(ind, 0x10, &n)", src)
        self.assertNotIn("qmi_message_get_raw_tlv(ind, 0x17", src)
        self.assertIn("scan_networks_append", src)
        self.assertIn('json_object_object_add(out, "cells", json_object_new_array())', src)
        self.assertIn('json_object_object_add(out, "networks", networks)', src)
        self.assertIn("scan every NR band reported by module capability", src)
        js = read(
            "package/luci-app-ckb01-modem/htdocs/luci-static/resources/"
            "view/ckb01/cell.js")
        self.assertIn("return r==='lte'?'lte':'nr';", js)
        self.assertIn("b.disabled=readonly||busy||(i>0&&!c.ok)", js)
        self.assertIn("Network List", js)
        self.assertIn("result.networks", js)

    def test_nr_scan_stops_on_progress_and_cancel(self):
        src = read("package/ckb01-modem/src/cell.c")
        self.assertIn("SCAN_IDLE_TIMEOUT_US", src)
        self.assertIn("SCAN_ABORT_GRACE_US", src)
        self.assertIn("last_progress = now", src)
        self.assertIn("scan cancelled by request", src)
        self.assertIn("scan_collect(", src)
        self.assertIn("final_after_abort", src)
        self.assertNotIn("scan timed out/cancelled", src)
        js = read(
            "package/luci-app-ckb01-modem/htdocs/luci-static/resources/"
            "view/ckb01/cell.js")
        self.assertIn("Job cancelled", js)
        self.assertIn("· partial", js)

    def test_sms_feature_removed(self):
        self.assertFalse((REPO / "package/ckb01-modem/console/sms.c").exists())
        self.assertFalse((REPO / "package/ckb01-modem/console/store.c").exists())
        self.assertFalse(
            (REPO / "package/luci-app-ckb01-modem/htdocs/luci-static/resources/"
                    "view/ckb01/sms.js").exists())
        for rel in (
            "package/ckb01-modem/Makefile",
            "package/luci-app-ckb01-modem/Makefile",
            "package/luci-app-ckb01-modem/root/usr/share/luci/menu.d/"
            "luci-app-ckb01-modem.json",
            "package/luci-app-ckb01-modem/root/usr/share/rpcd/acl.d/"
            "luci-app-ckb01-modem.json",
            "package/luci-app-ckb01-modem/htdocs/luci-static/resources/ckb01/"
            "api.js",
            "package/ckb01-modem/files/ckb01-console-init",
        ):
            self.assertNotIn("sms", read(rel).lower(), rel)
        self.assertNotIn("libsqlite3", read("package/ckb01-modem/Makefile"))

    def test_cellular_apn_authentication(self):
        proto = read("package/ckb01-modem/files/ckb01_qmi.sh")
        for option in ("auth", "username", "password"):
            self.assertIn(f" proto_config_add_string {option}", proto)
        self.assertIn(
            '/usr/sbin/ckb01-session "$interface" "$apn" "$endpoint" '
            '"$auth" "$username" "$password"', proto)
        self.assertIn(
            '[ "$apn" = plus.4g ] && [ -z "$auth" ] && '
            '[ -z "$username" ] && [ -z "$password" ]', proto)
        self.assertIn("auth=chap; username=plus; password=4g", proto)
        session = read("package/ckb01-modem/files/ckb01-session")
        self.assertIn(
            'ckb01-modem connect "$apn" "$interface" "$endpoint" '
            '"$auth" "$username" "$password"', session)
        src = read("package/ckb01-modem/src/session.c")
        self.assertIn("auth_code(auth)", src)
        self.assertIn("qmi_message_add_raw_tlv(q, 0x17", src)
        self.assertIn("qmi_message_add_raw_tlv(q, 0x18", src)
        self.assertIn('!strcmp(reason, "06003200")', src)
        self.assertIn('!strcmp(reason, "0200e700")', src)
        self.assertIn('!strcmp(reason, "0200d200")', src)
        self.assertIn("IPv6 start rejected as IPv4-only", src)
        self.assertIn("ensure_profile_apn", src)
        ui = read(
            "package/luci-app-ckb01-modem/htdocs/luci-static/resources/"
            "protocol/ckb01_qmi.js")
        self.assertIn("form.ListValue, 'auth'", ui)
        self.assertIn("form.Value, 'username'", ui)
        self.assertIn("form.Value, 'password'", ui)
        self.assertIn("o.password = true;", ui)
        defaults = read("files/etc/uci-defaults/99-ckb01-network")
        self.assertIn("set network.cellular.apn='plus.4g'", defaults)
        self.assertIn("set network.cellular.auth='chap'", defaults)
        self.assertIn("set network.cellular.username='plus'", defaults)
        self.assertIn("set network.cellular.password='4g'", defaults)

    def test_fresh_radio_default_uses_all_supported_bands(self):
        src = read("package/ckb01-modem/src/radio_policy.c")
        self.assertIn("static bool fresh_default(Modem *m)", src)
        self.assertIn('text(def, "mode", "auto");', src)
        self.assertIn('text(def, "nr_mode", "sa");', src)
        self.assertIn('text(def, "lte_bands", "all");', src)
        self.assertIn('text(def, "nr_sa_bands", "all");', src)
        self.assertIn('text(def, "nr_nsa_bands", "all");', src)
        self.assertIn('json_tokener_parse("[\\"nr\\",\\"lte\\"]")', src)
        self.assertIn("static bool legacy_default(json_object *saved)", src)
        self.assertIn("static const int lte[] = {1, 41, 42}, sa[] = {77};",
                      src)
        self.assertIn("if (nas && !legacy_default(saved))", src)
        self.assertIn("result = fresh_default(m);", src)
        self.assertNotIn('add16(q, 0x11, 0x50);', src)

    def test_single_oatp_runtime(self):
        self.assertFalse((REPO / "files/usr/lib/oatp").exists())
        self.assertFalse((REPO / "files/usr/sbin/oatprsync").exists())
        self.assertIn("/usr/lib/ckb01-oem/runtime",
                      read("package/ckb01-oem-tools/files/oatprsync"))

    def test_thrift_heartbeat_daemon(self):
        init = read("package/ckb01-modem/files/ckb01-heartbeat-init")
        self.assertIn("/usr/sbin/ckb01-hb", init)
        self.assertNotIn("uhttpd", init)
        self.assertNotIn("19888", init)
        src = read("package/ckb01-modem/hb/ckb01-hb.c")
        self.assertIn("MsgSendAndRecieve", src)
        self.assertIn("HeartBeatSignal", src)
        self.assertIn("#define PORT\t\t19888", src)
        self.assertIn("#define INTERVAL\t9", src)
        self.assertIn('#define SESSION_ID\t"424242"', src)
        self.assertIn("#define REPLY_LEN\t(sizeof(reply) - 1)", src)
        self.assertIn("\\x80\\x01\\x00\\x02", src)
        mk = read("package/ckb01-modem/Makefile")
        self.assertIn("$(PKG_BUILD_DIR)/hb/ckb01-hb.c", mk)
        self.assertIn("$(PKG_BUILD_DIR)/ckb01-hb $(1)/usr/sbin/", mk)

    def test_legacy_lint_placeholders_stay_out_of_overlay(self):
        s = read("build.sh")
        for rel in (
            "etc/preinit",
            "lib/preinit/06_ckb01_hb",
            "lib/preinit/82_config_generate",
            "etc/init.d/ckb01-apps",
            "etc/init.d/ckb01-autosave",
            "etc/init.d/ckb01-settings",
            "usr/sbin/ckb01-save",
            "usr/sbin/ckb01-autosaved",
            "usr/sbin/ckb01-hb-start",
        ):
            self.assertTrue((REPO / "files" / rel).is_file(), rel)
            self.assertIn(rel, s)
        self.assertTrue((REPO / "tools/initramfs-init").is_file())
        self.assertTrue(
            (REPO / "package/ckb01-heartbeat/src/ckb01-hb.c").is_file())


class TestSimControl(unittest.TestCase):
    def test_sim_backend(self):
        codec = read("package/ckb01-modem/src/codec.c")
        for fn in ("sim_card_status_decode", "sim_slot_status_decode",
                   "sim_ef_dir_decode"):
            self.assertIn(fn, codec)
        transport = read("package/ckb01-modem/src/transport.c")
        self.assertIn("json_object *sim_control(Modem *m, int argc, char **argv)", transport)
        self.assertIn("request(m, 11, 0x46,", transport)
        self.assertIn("request(m, 11, 0x38,", transport)
        self.assertIn("request(m, 11, 0x21,", transport)
        main = read("package/ckb01-modem/src/main.c")
        self.assertIn("sim status|slot N|profile SLOT AID", main)
        self.assertIn("sim_control(&m, argc - i, argv + i)", main)
        qmi = read("package/ckb01-modem/console/qmi.c")
        for token in ("air_sim_refresh", "sim_auto_check", "sim_read_record",
                      "0x47", "0x21", "0x46"):
            self.assertIn(token, qmi)
        daemon = read("package/ckb01-modem/console/daemon.c")
        for token in ('"ckb01.sim"', "sim_status", "sim_start", "sim_slot",
                      "sim_profile", "sim_mode"):
            self.assertIn(token, daemon)
        console = REPO / "package/ckb01-modem/console"
        self.assertFalse((console / "sim.c").exists())
        self.assertFalse((REPO / "package/ckb01-modem/src/sim.c").exists())
        self.assertIn("console/,daemon.c qmi.c wire.c metrics.c",
                      read("package/ckb01-modem/Makefile"))

    def test_sim_ui_and_acl(self):
        api = read("package/luci-app-ckb01-modem/htdocs/luci-static/resources/"
                   "ckb01/api.js")
        for token in ("object:'ckb01.sim'", "simStatus", "simSlot",
                      "simProfile", "simMode"):
            self.assertIn(token, api)
        ui = read("package/luci-app-ckb01-modem/htdocs/luci-static/resources/"
                  "view/ckb01/overview.js")
        for token in ("'Switch Slot'", "'Switch USIM'", "'Apply Mode'",
                      "api.simStatus()", "api.simSlot(", "api.simProfile(",
                      "api.simMode(", "Manual", "Auto"):
            self.assertIn(token, ui)
        acl = json.loads(read(
            "package/luci-app-ckb01-modem/root/usr/share/rpcd/acl.d/"
            "luci-app-ckb01-modem.json"))["luci-app-ckb01-modem"]
        self.assertEqual(acl["read"]["ubus"]["ckb01.sim"], ["status"])
        self.assertEqual(acl["write"]["ubus"]["ckb01.sim"],
                         ["slot", "profile", "mode"])


class TestBuildConfiguration(unittest.TestCase):
    def test_build_pins_nss_and_tree(self):
        s = read("build.sh")
        self.assertIn("980082901e8f52c097d6a5c37e755010f2e46a4e", s)
        self.assertIn("1f60d7e9409930bbd298eae1831c5b76d21eb1d2", s)
        self.assertIn("0001-qualcommax-add-oppo-ckb01.patch", s)
        self.assertIn("0002-generic-initramfs-usb-root.patch", s)
        self.assertIn("0003-nss-wifi-drv-rmnet-redir.patch", s)
        self.assertIn("950-ckb01-sdx55-mhi.patch", s)
        self.assertIn("951-ckb01-mhi-diagnostics.patch", s)
        self.assertIn("611-ckb01-cfg80211-mac80211-background-cac.patch", s)
        self.assertIn("919-ckb01-ath11k-background-radar.patch", s)
        self.assertIn("964-AP-use-background-radar-only-up-to-80-MHz.patch", s)
        self.assertIn("mac80211/patches/nss-wifi/919-", s)
        self.assertIn("hostapd/patches/964-", s)
        self.assertIn("ckb01-usb-image.py", s)

    def test_config_seed_required_features(self):
        s = read("config.seed")
        for symbol in (
            "CONFIG_TARGET_qualcommax_ipq807x_DEVICE_oppo_ckb01=y",
            "CONFIG_TARGET_ROOTFS_INITRAMFS=y",
            "CONFIG_TARGET_ROOTFS_SQUASHFS=n",
            "CONFIG_TARGET_ROOTFS_EXT4FS=n",
            "CONFIG_TARGET_ROOTFS_TARGZ=y",
            "CONFIG_PACKAGE_ckb01-modem=y",
            "CONFIG_PACKAGE_ckb01-oem-tools=y",
            "CONFIG_PACKAGE_luci-app-ckb01-modem=y",
            "CONFIG_PACKAGE_kmod-nss-wifi-drv=y",
            "CONFIG_ATH11K_NSS_WIFI=y",
            "CONFIG_NSS_FIRMWARE_VERSION_12_5=y",
            "CONFIG_PACKAGE_kmod-mhi-pci-generic=y",
            "CONFIG_PACKAGE_kmod-rmnet=y",
            "CONFIG_PACKAGE_wpad-basic-mbedtls=y",
        ):
            self.assertIn(symbol, s)


if __name__ == "__main__":
    unittest.main()
