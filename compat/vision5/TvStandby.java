package com.miaoweiwei.flowcast;

final class TvStandby {
    // State values are supplied by the native DNS-SD responder.
    static String discoveryStatus(int state) {
        switch (state) {
        case 1: return "离线，等待局域网";
        case 2: return "正在发布 AirPlay 服务";
        case 3: return "正在广播，等待连接";
        default: return "正在检查广播状态";
        }
    }

    static String serviceText(String advertisedName, int state, boolean sessionActive, boolean homePane) {
        if (state != 3 || advertisedName.isEmpty()) return "";
        String nameLine = "AirPlay 名称：" + advertisedName;
        if (sessionActive || !homePane) return nameLine;
        return nameLine + "\nMac、iPhone 或 iPad 连入同一局域网后，在「控制中心 → 屏幕镜像」选择上方名称。" +
            "\nMac 可在「系统设置 → 显示器」中选择「用作 → 扩展显示器」。";
    }

    static boolean panelVisible(boolean requested, boolean showingVideo) {
        return requested || !showingVideo;
    }

    static boolean idleForSettings(boolean nativeIdle, int reportedClients, int connections, boolean showingVideo) {
        return nativeIdle && reportedClients == 0 && connections == 0 && !showingVideo;
    }
}
