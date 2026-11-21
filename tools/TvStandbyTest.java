package com.miaoweiwei.flowcast;

public final class TvStandbyTest {
    public static void main(String[] args) {
        if (!TvStandbyTest.class.desiredAssertionStatus()) throw new IllegalStateException("Run with -ea");
        String name = "客厅屏幕 (2)";
        String idle = TvStandby.serviceText(name, true, false, true);
        assert idle.contains(name) && idle.contains("同一局域网") && idle.contains("屏幕镜像");
        assert idle.contains("扩展显示器") && idle.contains("iPhone") && idle.contains("iPad");
        assert TvStandby.serviceText("", true, false, true).isEmpty(); // Awaiting native handshake.
        assert TvStandby.serviceText(name, false, false, true).isEmpty(); // Stopping or failed.
        String active = TvStandby.serviceText(name, true, true, true);
        assert active.contains(name) && !active.contains("屏幕镜像");
        assert TvStandby.serviceText(name, true, false, false).equals(active); // Keep settings compact.
        assert TvStandby.panelVisible(false, false); // No video, including the first frame after connect.
        assert !TvStandby.panelVisible(false, true);
        assert TvStandby.panelVisible(true, true);
        System.out.println("PASS TV standby guidance, advertised name, compact controls, video-only hiding");
    }
}
