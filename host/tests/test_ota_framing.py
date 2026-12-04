"""Unit tests for LY framing, OTA checksum packaging, and DEV_INFO parsing."""

from __future__ import annotations

import struct
import unittest
from unittest.mock import patch

from trofeo.ly_protocol import (
    CHUNK_PAYLOAD_SIZE,
    CTRL_SUB_BRIGHTNESS,
    DATA_SUB_OTA,
    HEADER_SIZE,
    PACKET_SIZE,
    TRANSFER_UNIT,
    build_ctrl_packet,
    build_data_stream,
    check_ack,
    parse_device_info,
)
from trofeo.open_protocol import (
    CAP_FRAME_JPEG,
    CFG_FLAG_IDLE_ONLY,
    CFG_FLAG_SET_IDLE_TIMEOUT,
    CMD_INFO,
    CMD_FRAME_JPEG,
    CMD_PACKET_SIZE,
    CMD_PING,
    CMD_SET_DISPLAY_CFG,
    FB_HEIGHT,
    FRAME_FLAG_HOLD,
    FRAME_FLAG_VSYNC,
    MAX_IDLE_TIMEOUT_MS,
    REPLY_MAGIC,
    OpenReply,
    OpenTrofeoDevice,
    USB_DIAG_MAGIC,
    build_open_cmd,
    parse_open_reply,
    parse_usb_diag,
)
from trofeo.ota import compute_ota_checksum, looks_like_arm_image, pack_ota_image, verify_ota_payload
from trofeo.stream import build_animated_rgb565_frames


class TestLyProtocolAndOta(unittest.TestCase):
    def test_ctrl_packet_layout(self) -> None:
        pkt = build_ctrl_packet(CTRL_SUB_BRIGHTNESS, struct.pack("<I", 65))
        self.assertEqual(len(pkt), TRANSFER_UNIT)
        self.assertEqual(pkt[0:2], b"\x02\xff")
        self.assertEqual(pkt[8], 0x02)
        self.assertEqual(struct.unpack_from("<I", pkt, 16)[0], 65)
        self.assertTrue(all(b == 0 for b in pkt[20:]))

    def test_data_stream_alignment_and_headers(self) -> None:
        payload = bytes(range(256)) * 5  # 1280 bytes -> 3 chunks (496, 496, 288) -> padded to 4 packets (2048 B)
        stream = build_data_stream(DATA_SUB_OTA, payload)
        self.assertEqual(len(stream), 4 * PACKET_SIZE)

        # Check all 3 active packets
        for idx, expected_len in enumerate((496, 496, 288)):
            off = idx * PACKET_SIZE
            m0, m1, total_len, chunk_len, sub_cmd, num_chunks, pkt_idx = struct.unpack_from(
                "<BBIHBHH", stream, off
            )
            self.assertEqual((m0, m1), (0x01, 0xFF))
            self.assertEqual(total_len, len(payload))
            self.assertEqual(chunk_len, expected_len)
            self.assertEqual(sub_cmd, DATA_SUB_OTA)
            self.assertEqual(num_chunks, 3)
            self.assertEqual(pkt_idx, idx)
            start = idx * CHUNK_PAYLOAD_SIZE
            self.assertEqual(
                stream[off + HEADER_SIZE : off + HEADER_SIZE + expected_len],
                payload[start : start + expected_len],
            )
        # 4th packet is zero padding
        self.assertEqual(stream[3 * PACKET_SIZE :], bytes(PACKET_SIZE))

    def test_ota_checksum_be32(self) -> None:
        raw = b"\x0e\x00\x00\xea" + bytes([0x12, 0x34, 0x56, 0x78]) * 16
        ota_bytes, info = pack_ota_image(raw)
        self.assertTrue(info.looks_like_arm_vector_table)
        self.assertEqual(info.raw_size, len(raw))
        self.assertEqual(info.ota_size, len(raw) + 4)
        self.assertEqual(info.checksum_be32, compute_ota_checksum(raw))
        self.assertTrue(verify_ota_payload(ota_bytes))
        self.assertFalse(verify_ota_payload(ota_bytes[:-1] + bytes([ota_bytes[-1] ^ 1])))

    def test_parse_device_info(self) -> None:
        reply = bytearray(512)
        reply[0:2] = b"\x03\xff"
        reply[8] = 0x01
        struct.pack_into(
            "<IIIIIIII",
            reply,
            16,
            0x12345678,  # DeviceID
            0x00040002,  # lcd_type
            1920,
            599,
            65,
            0,
            2,
            0x89,
        )
        csum = sum(reply[16 : 16 + 0x3C]) & 0xFFFFFFFF
        struct.pack_into("<I", reply, 16 + 0x3C, csum)

        self.assertTrue(check_ack(bytes(reply)))
        info = parse_device_info(bytes(reply))
        self.assertEqual(info.device_id_hex, "12345678")
        self.assertEqual(info.width, 1920)
        self.assertEqual(info.height, 599)
        self.assertEqual(info.backlight, 65)
        self.assertEqual(info.logo_angle, 2)
        self.assertEqual(info.xy_offset, 0x89)
        self.assertTrue(info.checksum_ok)
        self.assertTrue(looks_like_arm_image(b"\x18\xf0\x9f\xe5" + bytes(28)))

    def test_open_protocol_cmd_and_reply(self) -> None:
        pkt = build_open_cmd(CMD_PING, seq=42, arg0=0x12345678, payload_len=1024)
        self.assertEqual(len(pkt), CMD_PACKET_SIZE)
        magic, cmd, flags, seq, plen, arg0 = struct.unpack_from("<IHHIII", pkt, 0)
        self.assertEqual(magic, 0x464F4454)
        self.assertEqual((cmd, flags, seq, plen, arg0), (CMD_PING, 0, 42, 1024, 0x12345678))

        raw_rep = struct.pack(
            "<IHHIIIII16s20s",
            REPLY_MAGIC,
            CMD_INFO,
            0,
            42,
            (1920 << 16) | 462,
            (80 << 16) | 60,
            (1 << 16) | 0,
            0x380000,
            b"TDOF-V0.5-USB",
            b"",
        )
        rep = parse_open_reply(raw_rep)
        self.assertEqual(rep.cmd, CMD_INFO)
        self.assertEqual(rep.status, 0)
        self.assertEqual(rep.fw_ver, "TDOF-V0.5-USB")
        self.assertEqual(rep.val0, (1920 << 16) | 462)
        self.assertEqual(rep.capabilities, 0)
        raw_rep = raw_rep[:44] + struct.pack("<I", CAP_FRAME_JPEG) + raw_rep[48:]
        self.assertEqual(parse_open_reply(raw_rep).capabilities, CAP_FRAME_JPEG)
        self.assertEqual(parse_open_reply(raw_rep).usb_in_failures, 0)
        raw_rep = raw_rep[:48] + struct.pack("<II", 3, 2) + raw_rep[56:]
        rep = parse_open_reply(raw_rep)
        self.assertEqual((rep.usb_in_failures, rep.usb_reattaches), (3, 2))

    def test_usb_diag_block(self) -> None:
        words = [USB_DIAG_MAGIC, 1 | (3 << 8) | (1 << 16) | (1 << 24), 7, 5, 1, 2, 0x4,
                 0, 9, 0, 2, 0xFFFF, 0x10000200, 0x204, 0, 1 | (64 << 16)]
        diag = parse_usb_diag(struct.pack("<16I", *words))
        self.assertEqual((diag.version, diag.init_variant, diag.hs_latched, diag.configured), (1, 3, True, True))
        self.assertEqual((diag.bus_resets, diag.cfg_hs_served, diag.cfg_fs_served, diag.speed_mixed), (7, 5, 1, 2))
        self.assertEqual((diag.reattaches, diag.bulk_out_active, diag.bulk_out_complete, diag.in_limit),
                         (9, True, False, 64))
        self.assertEqual(diag.as_dict()["ep9_dma_ctrl"], "0x10000200")
        with self.assertRaises(ValueError):
            parse_usb_diag(bytes(64))
        words[1] = 2 | (9 << 8) | (2 << 16) | (1 << 24)
        words[6] = (3 << 16) | 0x74
        words[15] = 1 | (200 << 4) | (64 << 16)
        v2 = parse_usb_diag(struct.pack("<16I", *words))
        self.assertEqual((v2.speed_decision, v2.hs_latched, v2.fs_decisions, v2.fs_linestat,
                          v2.last_fs_reads, v2.in_limit), ("full", False, 3, 0x74, 200, 64))

    def test_open_recovers_once_over_ep0(self) -> None:
        device = OpenTrofeoDevice()
        probes = [IOError("Short command write: 64/512"), None]

        def probe() -> None:
            err = probes.pop(0)
            if err:
                raise err

        with patch("trofeo.open_protocol.claim_trofeo_usb", return_value=(object(), None)), \
                patch.object(device, "_probe", side_effect=probe), \
                patch.object(device, "_request_reattach", return_value=True) as reattach, \
                patch.object(device, "_reclaim") as reclaim, \
                patch.dict("os.environ", {}, clear=False):
            import os
            os.environ.pop("TROFEO_NO_USB_RECOVERY", None)
            device.open()
        self.assertEqual(device.usb_recoveries, 1)
        reattach.assert_called_once()
        reclaim.assert_called_once()

    def test_probe_always_sets_in_packet_limit(self) -> None:
        device = OpenTrofeoDevice()
        for env, want in (({}, 64), ({"TROFEO_IN_PACKET": "512"}, 512)):
            with self.subTest(env=env), patch.dict("os.environ", env, clear=False), \
                    patch.object(device, "set_config", return_value=True) as set_config:
                import os
                if not env:
                    os.environ.pop("TROFEO_IN_PACKET", None)
                device._probe()
                self.assertEqual(set_config.call_args.args[1], want)
                self.assertEqual(device.in_packet, want)

    def test_open_gives_up_on_old_firmware(self) -> None:
        device = OpenTrofeoDevice()
        with patch("trofeo.open_protocol.claim_trofeo_usb", return_value=(object(), None)), \
                patch.object(device, "_probe", side_effect=IOError("Short command write: 64/512")), \
                patch.object(device, "_request_reattach", return_value=False):
            with self.assertRaisesRegex(IOError, "64/512"):
                device.open()

    def test_native_jpeg_uses_unpadded_size_and_rejects_receive_only_firmware(self) -> None:
        device = OpenTrofeoDevice()
        jpeg = b"\xff\xd8" + bytes(510) + b"\xff\xd9"
        reply = OpenReply(CMD_FRAME_JPEG, 0, 1, 1024, 0, 1, 0x400000, "TDOF-DISP-0.6", CAP_FRAME_JPEG)
        with patch.object(device, "transact", return_value=reply) as transact:
            device.send_jpeg_frame(jpeg, hold=True)
            transact.assert_called_once_with(
                CMD_FRAME_JPEG, arg0=len(jpeg), payload=jpeg.ljust(1024, b"\0"),
                flags=FRAME_FLAG_VSYNC | FRAME_FLAG_HOLD,
            )
            transact.return_value = OpenReply(CMD_FRAME_JPEG, 0, 2, 1024, 0, 2, 0x600000, "TDOF-DISP-0.5")
            with self.assertRaisesRegex(RuntimeError, "hardware JPEG"):
                device.send_jpeg_frame(jpeg)

    def test_native_rgb565_frames_follow_firmware_stride(self) -> None:
        device = OpenTrofeoDevice()
        for width in (544, 592):
            with self.subTest(width=width):
                frame_size = width * FB_HEIGHT * 2
                reply = OpenReply(CMD_INFO, 0, 1, (1920 << 16) | 462, 0, 0, frame_size, "TDOF")
                with patch.object(device, "transact", return_value=reply) as transact:
                    self.assertEqual(device.get_info().framebuffer_width, width)
                    frame, = build_animated_rgb565_frames(1, framebuffer_width=width)
                    self.assertEqual(len(frame), frame_size)
                    device.send_raw_frame(frame, wait_vsync=True)
                    self.assertIs(transact.call_args.kwargs["payload"], frame)
                    self.assertEqual(transact.call_args.kwargs["flags"], FRAME_FLAG_VSYNC)
                    device.send_raw_frame(frame, wait_vsync=True, hold=True)
                    self.assertEqual(transact.call_args.kwargs["flags"], FRAME_FLAG_VSYNC | FRAME_FLAG_HOLD)

    def test_idle_timeout_config_command(self) -> None:
        device = OpenTrofeoDevice()
        reply = OpenReply(CMD_SET_DISPLAY_CFG, 0, 1, 30, 0, 5000, 0, "TDOF-DISP-0.5")
        with patch.object(device, "transact", return_value=reply) as transact:
            device.set_idle_timeout(5000)
            self.assertEqual(transact.call_args.args[0], CMD_SET_DISPLAY_CFG)
            self.assertEqual(
                transact.call_args.kwargs["flags"],
                CFG_FLAG_SET_IDLE_TIMEOUT | CFG_FLAG_IDLE_ONLY,
            )
            self.assertEqual(transact.call_args.kwargs["arg2"], 5000)
            device.set_idle_timeout(0)
            self.assertEqual(transact.call_args.kwargs["arg2"], 0)
        with self.assertRaises(ValueError):
            device.set_idle_timeout(-1)
        with self.assertRaises(ValueError):
            device.set_idle_timeout(MAX_IDLE_TIMEOUT_MS + 1)


if __name__ == "__main__":
    unittest.main()
