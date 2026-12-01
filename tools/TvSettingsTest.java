package com.miaoweiwei.flowcast;

import java.util.HashMap;
import java.util.Map;

public final class TvSettingsTest {
    public static void main(String[] args) {
        Map<String, Object> stored = new HashMap<>();
        Map<String, Object> cached = new HashMap<>();
        TvSettings settings = new TvSettings();
        Runnable reload = () -> { cached.clear(); cached.putAll(stored); };
        assert !settings.save(() -> { cached.put("resMode", "smooth"); return false; }, reload);
        assert !settings.save(() -> { cached.put("pinMode", 2); throw new IllegalStateException(); }, reload);
        assert settings.save(() -> {
            cached.put("audioEnabled", false);
            stored.putAll(cached);
            return true;
        }, reload);
        assert !stored.containsKey("resMode") && !stored.containsKey("pinMode") : "Failed selection was saved later";
        assert Boolean.FALSE.equals(stored.get("audioEnabled"));

        Runnable brokenReload = () -> { throw new IllegalStateException("storage unavailable"); };
        assert !settings.save(() -> { cached.put("resMode", "smooth"); return false; }, brokenReload);
        assert !settings.save(() -> { throw new AssertionError("Flushed dirty cache"); }, brokenReload);
        assert !settings.recover(brokenReload);
        assert settings.save(() -> { stored.putAll(cached); return true; }, reload);
        assert !stored.containsKey("resMode") : "Recovery committed an earlier failed selection";
    }
}
