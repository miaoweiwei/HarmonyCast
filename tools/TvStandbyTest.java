package com.miaoweiwei.flowcast;

public final class TvStandbyTest {
    public static void main(String[] args) {
        if (!TvStandbyTest.class.desiredAssertionStatus()) throw new IllegalStateException("Run with -ea");
        String name = "客厅屏幕 (2)";
        assert TvStandby.discoveryStatus(0).equals("正在检查广播状态");
        assert TvStandby.discoveryStatus(1).equals("离线，等待局域网");
        assert TvStandby.discoveryStatus(2).equals("正在发布 AirPlay 服务");
        assert TvStandby.discoveryStatus(3).equals("正在广播，等待连接");
        String idle = TvStandby.serviceText(name, 3, false, true);
        assert idle.contains(name) && idle.contains("同一局域网") && idle.contains("屏幕镜像");
        assert idle.contains("扩展显示器") && idle.contains("iPhone") && idle.contains("iPad");
        assert TvStandby.serviceText("", 3, false, true).isEmpty();
        for (int pending = 0; pending < 3; pending++) {
            assert TvStandby.serviceText(name, pending, false, true).isEmpty();
        }
        String active = TvStandby.serviceText(name, 3, true, true);
        assert active.contains(name) && !active.contains("屏幕镜像");
        assert TvStandby.serviceText(name, 3, false, false).equals(active); // Keep settings compact.
        // Zero authenticated clients can also mean a sender is entering the PIN.
        assert !TvStandby.idleForSettings(false, 0, 0, false);
        assert !TvStandby.idleForSettings(true, 1, 0, false);
        assert !TvStandby.idleForSettings(true, 0, 1, false);
        assert !TvStandby.idleForSettings(true, 0, 0, true);
        assert TvStandby.idleForSettings(true, 0, 0, false);
        assert TvStandby.panelVisible(false, false); // No video, including the first frame after connect.
        assert !TvStandby.panelVisible(false, true);
        assert TvStandby.panelVisible(true, true);
        System.out.println("PASS TV standby guidance, advertised name, compact controls, video-only hiding");
    }
}
