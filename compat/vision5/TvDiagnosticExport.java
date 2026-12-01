package com.miaoweiwei.flowcast;

import java.io.IOException;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.Map;
import java.util.UUID;

import ohos.aafwk.ability.DataAbilityHelper;
import ohos.app.Context;
import ohos.app.Environment;
import ohos.data.rdb.ValuesBucket;
import ohos.media.photokit.metadata.AVStorage;
import ohos.system.version.SystemVersion;
import ohos.utils.net.Uri;
import ohos.utils.zson.ZSONObject;

final class TvDiagnosticExport {
    static String save(Context context, Map<String, Object> report) throws IOException {
        report.put("sdkApi", SystemVersion.getSdkApiVersion());
        byte[] data = ZSONObject.toZSONString(report).getBytes(StandardCharsets.UTF_8);
        String filename = "FlowCast-diagnostics-" + UUID.randomUUID() + ".json";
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
                        } catch (Exception | LinkageError failedWrite) {
                            helper.delete(item, null);
                            throw failedWrite;
                        }
                        return "下载/" + filename;
                    }
                } finally {
                    // A cleanup error after a successful close must not create a second report.
                    try { helper.release(); } catch (RuntimeException | LinkageError ignored) {}
                }
            }
        } catch (Exception | LinkageError ignored) {
            // Some TV firmware has no usable public Downloads provider.
        }
        return TvDiagnosticFiles.save(() -> context.getExternalFilesDir(Environment.DIRECTORY_DOCUMENTS),
            context::getFilesDir, data);
    }
}
