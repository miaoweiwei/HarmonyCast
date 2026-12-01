package com.miaoweiwei.flowcast;

/** Matches a control command to its native reply on this receiver bridge. */
final class TvControlRequest {
    enum Result { SUCCESS, REFUSED, UNCONFIRMED }

    private int lastId;
    private boolean pending;

    boolean pending() { return pending; }

    int begin() {
        if (pending) return 0;
        pending = true;
        lastId = lastId == Integer.MAX_VALUE ? 1 : lastId + 1;
        return lastId;
    }

    Result finish(int id, int status) {
        if (!pending || id != lastId) return null;
        pending = false;
        if (status == 1) return Result.SUCCESS;
        if (status == 0) return Result.REFUSED;
        return Result.UNCONFIRMED;
    }
}
