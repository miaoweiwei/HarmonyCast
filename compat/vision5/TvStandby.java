package com.miaoweiwei.flowcast;

final class TvStandby {
    static String serviceText(String advertisedName, boolean listening, boolean sessionActive, boolean homePane) {
        if (!listening || advertisedName.isEmpty()) return "";
        String nameLine = "AirPlay 名称：" + advertisedName;
        if (sessionActive || !homePane) return nameLine;
        return nameLine + "\nMac、iPhone 或 iPad 连入同一局域网后，在「控制中心 → 屏幕镜像」选择上方名称。" +
            "\nMac 可在「系统设置 → 显示器」中选择「用作 → 扩展显示器」。";
    }

    static boolean panelVisible(boolean requested, boolean showingVideo) {
        return requested || !showingVideo;
    }
}
