"""Unit tests for V0.9 dashboard widget protocol and reference renderer."""

from __future__ import annotations

import unittest
from unittest.mock import patch

from trofeo.dashboard_ref import COL_BG, DashboardReferenceRenderer
from trofeo.open_protocol import (
    CAP_DASHBOARD,
    CMD_LAYOUT_SELECT,
    CMD_WIDGET_DATA,
    FB_BYTES,
    OpenReply,
    OpenTrofeoDevice,
    WidgetUpdate,
)


class TestDashboard(unittest.TestCase):
    def test_widget_pack_and_commands(self) -> None:
        item = WidgetUpdate(0, title="CPU", value="42.5 %", progress_pm=425, chart_sample=425, status=1, accent=0)
        raw = item.pack()
        self.assertEqual(len(raw), 48)

        dev = OpenTrofeoDevice()
        reply = OpenReply(CMD_WIDGET_DATA, 0, 1, 1, 0x200000, 1, 500, "TDOF-DISP-0.9", CAP_DASHBOARD)
        with patch.object(dev, "transact", return_value=reply) as transact:
            dev.select_layout(1)
            self.assertEqual(transact.call_args.args[0], CMD_LAYOUT_SELECT)
            dev.send_widget_data([item])
            self.assertEqual(transact.call_args.args[0], CMD_WIDGET_DATA)
            self.assertEqual(transact.call_args.kwargs["arg0"], 1)
            self.assertEqual(len(transact.call_args.kwargs["inline_data"]), 48)

    def test_reference_renderer_dimensions_and_updates(self) -> None:
        ref = DashboardReferenceRenderer()
        ref.select_layout(1)
        fb1 = ref.render_vyuy()
        self.assertEqual(len(fb1), FB_BYTES)
        ref.apply([
            WidgetUpdate(0, title="CPU", value="75.0 %", progress_pm=750, chart_sample=750, status=2),
            WidgetUpdate(0, chart_sample=820),
        ])
        fb2 = ref.render_vyuy()
        self.assertEqual(len(fb2), FB_BYTES)
        self.assertNotEqual(fb1, fb2)

        ref.select_layout(2)
        fb3 = ref.render_vyuy()
        self.assertEqual(len(fb3), FB_BYTES)
        self.assertNotEqual(fb2, fb3)


if __name__ == "__main__":
    unittest.main()
