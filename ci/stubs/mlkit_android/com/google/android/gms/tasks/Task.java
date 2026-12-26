package com.google.android.gms.tasks;

import java.util.concurrent.Executor;

public abstract class Task<TResult> {
    public abstract boolean isCanceled();

    public abstract boolean isSuccessful();

    public abstract Exception getException();

    public abstract TResult getResult();

    public abstract Task<TResult> addOnCompleteListener(
            Executor executor, OnCompleteListener<TResult> listener);
}
