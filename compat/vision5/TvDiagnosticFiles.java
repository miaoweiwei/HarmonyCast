package com.miaoweiwei.flowcast;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.OutputStream;
import java.util.function.Supplier;

/** Fallback when public Downloads is absent or rejected the report. */
final class TvDiagnosticFiles {
    static String save(Supplier<File> documents, Supplier<File> internal, byte[] data) throws IOException {
        try {
            return write(documents.get(), data);
        } catch (IOException | RuntimeException | LinkageError unavailable) {
            return write(internal.get(), data);
        }
    }

    private static String write(File directory, byte[] data) throws IOException {
        if (directory == null || (!directory.isDirectory() && !directory.mkdirs() && !directory.isDirectory())) {
            throw new IOException("无法访问诊断目录");
        }
        // createTempFile reserves a fresh filename atomically, including simultaneous exports.
        File result = File.createTempFile("FlowCast-diagnostics-", ".json", directory);
        try (OutputStream out = new FileOutputStream(result)) {
            out.write(data);
        } catch (IOException | RuntimeException failed) {
            result.delete();
            throw failed;
        }
        return result.getAbsolutePath();
    }
}
