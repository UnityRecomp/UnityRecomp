package dur.android;

import android.accounts.Account;
import android.accounts.AccountManager;
import android.accounts.AccountManagerCallback;
import android.accounts.AccountManagerFuture;
import android.content.Context;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import java.io.File;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.TimeUnit;
import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

/**
 * AccountManager of the host: the accounts the app adds itself (addAccountExplicitly, as an
 * SDK keeps its guest account), stored like Android's accounts database outside the app's
 * private folder, in userdata/android/system/accounts.json, and kept across runs. Accounts,
 * password and user data are read and written as AccountManagerService does for the
 * account's owner app; there are no authenticator services, so the methods that need one
 * (auth tokens, addAccount with a UI, confirmCredentials...) report themselves as
 * unimplemented through the service object.
 */
final class HostAccountManager extends AccountManager {
    private final File store;

    HostAccountManager(Context context) {
        super(context, (android.accounts.IAccountManager) java.lang.reflect.Proxy.newProxyInstance(
                android.accounts.IAccountManager.class.getClassLoader(),
                new Class<?>[] { android.accounts.IAccountManager.class },
                (proxy, method, args) -> {
                    if (method.getDeclaringClass() == Object.class)
                        return method.getName().equals("hashCode") ? System.identityHashCode(proxy)
                             : method.getName().equals("equals") ? proxy == args[0] : "HostAccountService";
                    throw Unimplemented.report("IAccountManager." + method.getName()
                            + ": the host keeps app-added accounts only (no authenticator services)");
                }));
        store = new File(context.getDataDir().getParentFile(), "system" + File.separator + "accounts.json");
    }

    // ---- storage: {"accounts":[{"name","type","password","userData":{...}}]}

    private synchronized JSONArray load() {
        try {
            if (!store.exists())
                return new JSONArray();
            JSONArray accounts = new JSONObject(new String(Files.readAllBytes(store.toPath()), StandardCharsets.UTF_8))
                    .optJSONArray("accounts");
            return accounts == null ? new JSONArray() : accounts;
        } catch (java.io.IOException | JSONException e) {
            throw new IllegalStateException("account store unreadable: " + store, e);
        }
    }

    private synchronized void save(JSONArray accounts) {
        try {
            store.getParentFile().mkdirs();
            File tmp = new File(store.getPath() + ".tmp");
            Files.write(tmp.toPath(), new JSONObject().put("accounts", accounts).toString(1).getBytes(StandardCharsets.UTF_8));
            Files.move(tmp.toPath(), store.toPath(), java.nio.file.StandardCopyOption.REPLACE_EXISTING,
                       java.nio.file.StandardCopyOption.ATOMIC_MOVE);
        } catch (java.io.IOException | JSONException e) {
            throw new IllegalStateException("account store not writable: " + store, e);
        }
    }

    private static int indexOf(JSONArray accounts, Account account) {
        for (int i = 0; i < accounts.length(); i++) {
            JSONObject a = accounts.optJSONObject(i);
            if (a != null && account.name.equals(a.optString("name")) && account.type.equals(a.optString("type")))
                return i;
        }
        return -1;
    }

    private static void check(Account account) {
        if (account == null)
            throw new IllegalArgumentException("account is null");
    }

    // ---- AccountManager

    @Override public Account[] getAccounts() {
        return getAccountsByType(null);
    }

    @Override public Account[] getAccountsByType(String type) {
        JSONArray accounts = load();
        List<Account> out = new ArrayList<>();
        for (int i = 0; i < accounts.length(); i++) {
            JSONObject a = accounts.optJSONObject(i);
            if (a != null && (type == null || type.equals(a.optString("type"))))
                out.add(new Account(a.optString("name"), a.optString("type")));
        }
        return out.toArray(new Account[0]);
    }

    @Override public boolean addAccountExplicitly(Account account, String password, Bundle userdata) {
        check(account);
        synchronized (this) {
            JSONArray accounts = load();
            if (indexOf(accounts, account) >= 0)
                return false;  // AccountManagerService: an existing account is not replaced
            try {
                JSONObject a = new JSONObject().put("name", account.name).put("type", account.type);
                if (password != null)
                    a.put("password", password);
                JSONObject data = new JSONObject();
                if (userdata != null)
                    for (String key : userdata.keySet()) {
                        Object v = userdata.get(key);
                        if (v != null)
                            data.put(key, String.valueOf(v));
                    }
                a.put("userData", data);
                accounts.put(a);
            } catch (JSONException e) {
                throw new IllegalStateException(e);
            }
            save(accounts);
            return true;
        }
    }

    @Override public boolean addAccountExplicitly(Account account, String password, Bundle extras,
                                                  java.util.Map<String, Integer> visibility) {
        return addAccountExplicitly(account, password, extras);
    }

    @Override public String getUserData(Account account, String key) {
        check(account);
        if (key == null)
            throw new IllegalArgumentException("key is null");
        JSONArray accounts = load();
        int i = indexOf(accounts, account);
        if (i < 0)
            return null;
        JSONObject data = accounts.optJSONObject(i).optJSONObject("userData");
        return data == null || !data.has(key) ? null : data.optString(key);
    }

    @Override public void setUserData(Account account, String key, String value) {
        check(account);
        if (key == null)
            throw new IllegalArgumentException("key is null");
        synchronized (this) {
            JSONArray accounts = load();
            int i = indexOf(accounts, account);
            if (i < 0)
                return;  // AccountManagerService ignores user data of an unknown account
            try {
                JSONObject a = accounts.getJSONObject(i);
                JSONObject data = a.optJSONObject("userData");
                if (data == null)
                    a.put("userData", data = new JSONObject());
                if (value == null)
                    data.remove(key);
                else
                    data.put(key, value);
            } catch (JSONException e) {
                throw new IllegalStateException(e);
            }
            save(accounts);
        }
    }

    @Override public String getPassword(Account account) {
        check(account);
        JSONArray accounts = load();
        int i = indexOf(accounts, account);
        return i < 0 || !accounts.optJSONObject(i).has("password") ? null : accounts.optJSONObject(i).optString("password");
    }

    @Override public boolean removeAccountExplicitly(Account account) {
        check(account);
        synchronized (this) {
            JSONArray accounts = load();
            int i = indexOf(accounts, account);
            if (i < 0)
                return false;
            accounts.remove(i);
            save(accounts);
            return true;
        }
    }

    @Override public AccountManagerFuture<Boolean> removeAccount(Account account, AccountManagerCallback<Boolean> callback,
                                                                 Handler handler) {
        boolean removed = removeAccountExplicitly(account);
        Done<Boolean> future = new Done<>(removed);
        if (callback != null)
            (handler != null ? handler : new Handler(Looper.getMainLooper())).post(() -> callback.run(future));
        return future;
    }

    /** A completed AccountManagerFuture (the operation ran synchronously on the local store). */
    private static final class Done<V> implements AccountManagerFuture<V> {
        private final V value;

        Done(V value) { this.value = value; }

        @Override public boolean cancel(boolean mayInterrupt) { return false; }
        @Override public boolean isCancelled() { return false; }
        @Override public boolean isDone() { return true; }
        @Override public V getResult() { return value; }
        @Override public V getResult(long timeout, TimeUnit unit) { return value; }
    }
}
