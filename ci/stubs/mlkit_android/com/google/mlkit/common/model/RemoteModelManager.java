package com.google.mlkit.common.model;

import com.google.android.gms.tasks.Task;
import java.util.Set;

public class RemoteModelManager {
    public static RemoteModelManager getInstance() {
        return new RemoteModelManager();
    }

    public Task<Boolean> isModelDownloaded(RemoteModel model) {
        throw new UnsupportedOperationException("Compile-time stub only");
    }

    public Task<Void> deleteDownloadedModel(RemoteModel model) {
        throw new UnsupportedOperationException("Compile-time stub only");
    }

    public <T extends RemoteModel> Task<Set<T>> getDownloadedModels(Class<T> clazz) {
        throw new UnsupportedOperationException("Compile-time stub only");
    }
}
