package com.google.mlkit.nl.translate;

import com.google.mlkit.common.model.RemoteModel;

public class TranslateRemoteModel extends RemoteModel {
    private final String language;

    private TranslateRemoteModel(String language) {
        this.language = language;
    }

    public String getLanguage() {
        return language;
    }

    public static class Builder {
        private final String language;

        public Builder(String language) {
            this.language = language;
        }

        public TranslateRemoteModel build() {
            return new TranslateRemoteModel(language);
        }
    }
}
