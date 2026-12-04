"""Regression cases for opening USB devices and reporting OTA progress."""

import errno
import unittest
from unittest.mock import Mock, patch

from usb.core import USBError

from trofeo.ly_protocol import claim_trofeo_usb, get_usb_backend
from trofeo.open_protocol import OpenTrofeoDevice
from trofeo.ota import flash_ota


class TestUsbInstall(unittest.TestCase):
    @patch("trofeo.ly_protocol.get_usb_backend")
    @patch("usb.util.claim_interface")
    @patch("usb.core.find")
    def test_macos_reuses_active_configuration(self, find, claim, backend):
        dev = Mock()
        dev.get_active_configuration.return_value.bConfigurationValue = 1
        find.return_value = iter([dev])
        with patch("trofeo.ly_protocol.sys.platform", "darwin"):
            opened, _ = claim_trofeo_usb(0x0416, 0x5408)
        self.assertIs(opened, dev)
        dev.set_configuration.assert_not_called()
        claim.assert_called_once_with(dev, 0)
        find.assert_called_once_with(find_all=True, idVendor=0x0416, idProduct=0x5408,
                                     backend=backend.return_value)

    @patch("trofeo.ly_protocol.get_usb_backend")
    @patch("usb.util.claim_interface")
    @patch("usb.core.find")
    def test_ambiguous_device_selection_stops_before_claim(self, find, claim, _backend):
        find.return_value = iter([Mock(), Mock()])
        with self.assertRaisesRegex(RuntimeError, "Multiple devices"):
            claim_trofeo_usb(0x0416, 0x5408)
        claim.assert_not_called()

    @patch("trofeo.ota.time.sleep")
    @patch("trofeo.ota.time.monotonic", side_effect=[0, 0.1, 1.1])
    def test_ota_timeout_with_partial_progress_raises(self, _clock, _sleep):
        dev = Mock()
        dev.get_ota_progress.return_value = 90
        with self.assertRaisesRegex(TimeoutError, "90"):
            flash_ota(dev, b"raw", poll_timeout_s=1)

    @patch("trofeo.ota.time.sleep")
    def test_ota_finalization_only_tolerates_device_removal(self, _sleep):
        dev = Mock()
        dev.get_ota_progress.side_effect = [90, USBError("device removed", errno=errno.ENODEV)]
        self.assertEqual(flash_ota(dev, b"raw"), [90])
        dev.get_ota_progress.side_effect = [90, USBError("I/O error", errno=errno.EIO)]
        with self.assertRaises(USBError):
            flash_ota(dev, b"raw")


class TestUsbBackendAndSpeed(unittest.TestCase):
    @patch("trofeo.ly_protocol._libusb_package_backend")
    @patch("usb.backend.libusb1.get_backend", return_value=None)
    @patch("trofeo.ly_protocol.Path.is_file", return_value=False)
    def test_macos_falls_back_to_libusb_package(self, _is_file, _system, package):
        with patch("trofeo.ly_protocol.sys.platform", "darwin"):
            self.assertIs(get_usb_backend(), package.return_value)

    @patch("trofeo.ly_protocol._libusb_package_backend")
    @patch("usb.backend.libusb1.get_backend")
    @patch("trofeo.ly_protocol.Path.is_file", return_value=True)
    def test_macos_prefers_homebrew(self, _is_file, system, package):
        with patch("trofeo.ly_protocol.sys.platform", "darwin"):
            self.assertIs(get_usb_backend(), system.return_value)
        package.assert_not_called()

    def _device(self, speed, packet=512):
        dev = OpenTrofeoDevice()
        dev._dev = Mock(speed=speed)
        dev._dev.get_active_configuration.return_value = {(0, 0): [Mock(wMaxPacketSize=packet)]}
        return dev

    def test_usb_speed_from_libusb(self):
        self.assertEqual(self._device(3).usb_speed, "high")
        self.assertTrue(self._device(3).high_speed)
        self.assertEqual(self._device(2).usb_speed, "full")
        self.assertFalse(self._device(2).high_speed)

    def test_usb_speed_from_endpoint_size(self):
        self.assertEqual(self._device(None, 512).usb_speed, "high")
        self.assertEqual(self._device(0, 64).usb_speed, "full")
        self.assertIsNone(self._device(None, 8).high_speed)
