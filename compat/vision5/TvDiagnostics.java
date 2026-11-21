package com.miaoweiwei.flowcast;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Deque;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.Locale;
import java.util.Iterator;
import java.util.LinkedHashMap;
import java.util.Map;

import ohos.aafwk.ability.DataAbilityHelper;
import ohos.app.Context;
import ohos.app.Environment;
import ohos.data.rdb.ValuesBucket;
import ohos.media.photokit.metadata.AVStorage;
import ohos.system.version.SystemVersion;
import ohos.utils.net.Uri;
import ohos.utils.zson.ZSONObject;

/** Only locally generated event descriptions and numeric measurements enter the report. */
final class TvDiagnostics {
    private final Deque<String> events = new ArrayDeque<>();
    private final SimpleDateFormat clock = new SimpleDateFormat("HH:mm:ss", Locale.ROOT);
    private long previousTimeNs;
    private int previousFrames;
    private int previousDecoded;
    double receiveFps;
    double decodeFps;

    void event(String description) {
        if (events.size() == 80) events.removeFirst();
        events.addLast(clock.format(new Date()) + "  " + description);
    }

    void sample(int frames, int decoded) {
        long now = System.nanoTime();
        double seconds = (now - previousTimeNs) / 1.0e9;
        boolean continuous = previousTimeNs != 0 && seconds > 0 && frames >= previousFrames && decoded >= previousDecoded;
        receiveFps = continuous ? (frames - previousFrames) / seconds : 0;
        decodeFps = continuous ? (decoded - previousDecoded) / seconds : 0;
        previousFrames = frames;
        previousDecoded = decoded;
        previousTimeNs = now;
    }

    String recent(int limit) {
        StringBuilder list = new StringBuilder();
        Iterator<String> iterator = events.descendingIterator();
        for (int i = 0; i < limit && iterator.hasNext(); i++) {
            if (i != 0) list.append('\n');
            list.append(iterator.next());
        }
        return list.toString();
    }

    byte[] report(Map<String, Object> stats) {
        Map<String, Object> data = new LinkedHashMap<>();
        data.put("schemaVersion", 1);
        data.put("timestampMs", System.currentTimeMillis());
        data.put("sdkApi", SystemVersion.getSdkApiVersion());
        data.put("stats", stats);
        data.put("receiveFps", receiveFps);
        data.put("decodeFps", decodeFps);
        data.put("events", new ArrayList<>(events));
        return ZSONObject.toZSONString(data).getBytes(StandardCharsets.UTF_8);
    }

    static String export(Context context, byte[] data) throws IOException {
        String filename = "FlowCast-diagnostics-" + System.currentTimeMillis() + ".json";
        // Some TV firmware has no public Downloads provider.
        try {
            Uri collection = AVStorage.Downloads.EXTERNAL_DATA_ABILITY_URI;
            DataAbilityHelper helper = DataAbilityHelper.creator(context, collection);
            if (helper != null) {
                try {
                    ValuesBucket values = new ValuesBucket();
                    values.putString(AVStorage.AVBaseColumns.DISPLAY_NAME, filename);
                    values.putString(AVStorage.AVBaseColumns.MIME_TYPE, "application/json");
                    int id = helper.insert(collection, values);
                    if (id > 0) {
                        Uri item = Uri.appendEncodedPathToUri(collection, Integer.toString(id));
                        try (OutputStream out = helper.obtainOutputStream(item)) {
                            out.write(data);
                        } catch (Exception failedWrite) {
                            helper.delete(item, null);
                            throw failedWrite;
                        }
                        return "下载/" + filename;
                    }
                } finally {
                    helper.release();
                }
            }
        } catch (Exception | LinkageError ignored) {
            // Fall back to the app's Documents directory and display its exact path.
        }
        File directory = context.getExternalFilesDir(Environment.DIRECTORY_DOCUMENTS);
        if (directory == null) directory = context.getFilesDir();
        File result = new File(directory, filename);
        try (OutputStream out = new FileOutputStream(result)) {
            out.write(data);
        } catch (IOException error) {
            result.delete();
            throw error;
        }
        return result.getAbsolutePath();
    }
}
