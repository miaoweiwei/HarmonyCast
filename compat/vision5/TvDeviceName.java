package com.miaoweiwei.flowcast;

import ohos.aafwk.ability.DataAbilityHelper;
import ohos.app.Context;
import ohos.sysappcomponents.settings.SystemSettings;
import ohos.system.DeviceInfo;

final class TvDeviceName {
    private static final String SHELL_NAME_PROPERTY = "com.miaoweiwei.flowcast.visionDeviceName";

    private TvDeviceName() {}

    static String currentSetting() {
        return clean(System.getProperty(SHELL_NAME_PROPERTY));
    }

    static String read(Context context, String personalized) {
        if (!personalized.isEmpty()) return personalized;
        DataAbilityHelper settings = DataAbilityHelper.creator(context);
        if (settings != null) {
            try {
                String name = clean(SystemSettings.getValue(settings, SystemSettings.General.DEVICE_NAME));
                if (!name.isEmpty()) return name;
            } catch (RuntimeException unavailable) {
                // Some television firmware only exposes the product name to applications.
            }
        }
        String name = clean(DeviceInfo.getName());
        if (!name.isEmpty()) return name;
        String model = clean(DeviceInfo.getModel());
        return model.isEmpty() ? "FlowCast" : model;
    }

    private static String clean(String name) {
        return name == null ? "" : name.trim();
    }
}
