package com.miaoweiwei.flowcast;

import java.util.function.BooleanSupplier;

final class TvSettings {
    private boolean dirty;

    boolean recover(Runnable reload) {
        if (!dirty) return true;
        try {
            reload.run();
            dirty = false;
            return true;
        } catch (RuntimeException unavailable) {
            return false;
        }
    }

    boolean save(BooleanSupplier commit, Runnable reload) {
        if (!recover(reload)) return false;
        dirty = true;
        try {
            if (commit.getAsBoolean()) {
                dirty = false;
                return true;
            }
        } catch (RuntimeException ignored) { }
        // A later flush writes the whole preferences cache, including earlier failed changes.
        recover(reload);
        return false;
    }
}
