package com.miaoweiwei.flowcast;

import java.io.DataInputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;

final class TvPairing {
    static String readCode(DataInputStream input, int length) throws IOException {
        if (length == 0) return "";
        if (length != 4) throw new IOException("配对码长度无效");
        byte[] digits = new byte[4];
        input.readFully(digits);
        for (byte digit : digits) {
            if (digit < '0' || digit > '9') throw new IOException("配对码格式无效");
        }
        return new String(digits, StandardCharsets.US_ASCII);
    }
}
