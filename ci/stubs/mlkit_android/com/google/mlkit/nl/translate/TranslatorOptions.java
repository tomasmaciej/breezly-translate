package com.google.mlkit.nl.translate;

public class TranslatorOptions {
    public static class Builder {
        public Builder setSourceLanguage(String lang) {
            return this;
        }

        public Builder setTargetLanguage(String lang) {
            return this;
        }

        public TranslatorOptions build() {
            return new TranslatorOptions();
        }
    }
}
