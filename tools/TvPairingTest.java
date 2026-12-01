package com.miaoweiwei.flowcast;

import java.io.ByteArrayInputStream;
import java.io.DataInputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;

public final class TvPairingTest {
    private static String read(String payload, int length) throws IOException {
        return TvPairing.readCode(new DataInputStream(
            new ByteArrayInputStream(payload.getBytes(StandardCharsets.US_ASCII))), length);
    }

    private static void clearRequiresMatchingResult() {
        TvControlRequest clear = new TvControlRequest();
        int first = clear.begin();
        assert first > 0 && clear.pending();
        assert clear.begin() == 0 : "Duplicate clear request accepted";
        assert clear.finish(first + 1, 1) == null && clear.pending();
        assert clear.finish(first, -1) == TvControlRequest.Result.UNCONFIRMED;
        int retry = clear.begin();
        assert retry != first;
        assert clear.finish(first, 1) == null && clear.pending() : "Late acknowledgement accepted";
        assert clear.finish(retry, 0) == TvControlRequest.Result.REFUSED;
        assert clear.finish(clear.begin(), 2) == TvControlRequest.Result.UNCONFIRMED;
        assert clear.finish(clear.begin(), 1) == TvControlRequest.Result.SUCCESS;
        assert !clear.pending();
        assert clear.finish(0, 1) == null;
    }

    public static void main(String[] args) throws IOException {
        clearRequiresMatchingResult();
        assert read("0123", 4).equals("0123");
        assert read("", 0).isEmpty();
        for (String payload : new String[] {"123", "00000", "12x3", "12\n3"}) {
            try {
                read(payload, payload.length());
                throw new AssertionError("Invalid pairing packet accepted");
            } catch (IOException expected) { }
        }
        try {
            read("09", 4);
            throw new AssertionError("Truncated pairing packet accepted");
        } catch (IOException expected) { }
    }
}
