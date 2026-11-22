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

    public static void main(String[] args) throws IOException {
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
