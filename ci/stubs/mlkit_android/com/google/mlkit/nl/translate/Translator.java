package com.google.mlkit.nl.translate;

import com.google.android.gms.tasks.Task;
import com.google.mlkit.common.model.DownloadConditions;
import java.io.Closeable;

public interface Translator extends Closeable {
    Task<Void> downloadModelIfNeeded(DownloadConditions conditions);

    Task<String> translate(String text);

    @Override
    void close();
}
