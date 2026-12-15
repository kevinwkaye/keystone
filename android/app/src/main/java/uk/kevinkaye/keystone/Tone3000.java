package uk.kevinkaye.keystone;

import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.net.Uri;
import android.os.Bundle;
import android.util.Base64;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.security.MessageDigest;
import java.security.SecureRandom;
import java.util.Collections;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * TONE3000 inside Konsole (0.7.14), through their API's Select flow: you sign in and choose on
 * TONE3000's own page, it comes back here with the tone, and the model you tap is downloaded and
 * sent to Keystone. Nothing is fetched until it's asked for, and each capture keeps its maker's
 * credit. KEY is the publishable key, which is made to live in an app. The secret key never goes here.
 *
 * Everything runs on one thread, so there's only ever one token refresh at a time. Results go
 * to the page as KS.onTone({...}).
 */
final class Tone3000 {
    interface Page { void post(String json); }

    private static final String SITE = "https://www.tone3000.com";
    private static final String API = SITE + "/api/v1/";
    private static final String KEY = "t3k_pub_DA_1Io7_LCGAZ_WWYChlK03pqLgJZrDZ";
    static final String BACK = "keystone://tone3000";

    private final Context ctx;
    private final Page page;
    private final FileSender files;
    private final SharedPreferences prefs;
    private final ExecutorService work = Executors.newSingleThreadExecutor();
    private JSONObject tone;        // the one on screen, with its models

    Tone3000(Context ctx, Page page, FileSender files) {
        this.ctx = ctx;
        this.page = page;
        this.files = files;
        prefs = ctx.getSharedPreferences("tone3000", Context.MODE_PRIVATE);   // the app's own, and never backed up
    }

    private static final class Said extends Exception { Said(String why) { super(why); } }
    private interface Job { void run() throws Exception; }

    private void run(Job j) {
        work.execute(() -> {
            try { j.run(); }
            catch (Said e) { problem(e.getMessage()); }
            catch (IOException e) { problem("Couldn't reach TONE3000. Check your phone has internet, then try again"); }
            catch (Exception e) { problem("TONE3000 sent something Keystone didn't understand"); }
        });
    }

    private void post(JSONObject o) { page.post(o.toString()); }
    private void problem(String why) {
        try { post(new JSONObject().put("t", "problem").put("why", why).put("signedIn", signedIn())); } catch (Exception ignored) { }
    }

    private boolean signedIn() { return prefs.getString("refresh", null) != null; }

    // what the page needs when it opens
    String statusJson() {
        try { return new JSONObject().put("signedIn", signedIn()).put("user", new JSONObject(prefs.getString("user", "{}"))).put("credits", credits()).toString(); }
        catch (Exception e) { return "{}"; }
    }

    private JSONObject credits() {
        try { return new JSONObject(prefs.getString("credits", "{}")); } catch (Exception e) { return new JSONObject(); }
    }

    void signOut() {
        prefs.edit().remove("access").remove("refresh").remove("until").remove("user").apply();
        post(status());
    }

    private JSONObject status() {
        try { return new JSONObject(statusJson()).put("t", "status"); } catch (Exception e) { return new JSONObject(); }
    }

    // ---------------------------------------------------------------- choosing, on their page
    void browse(String gears) {
        try {
            String verifier = random(48), state = random(16);
            String challenge = url64(MessageDigest.getInstance("SHA-256").digest(verifier.getBytes("US-ASCII")));
            // kept on the phone: Android may close Keystone while you're choosing
            prefs.edit().putString("verifier", verifier).putString("state", state).apply();
            Uri u = Uri.parse(API + "oauth/authorize").buildUpon()
                    .appendQueryParameter("client_id", KEY)
                    .appendQueryParameter("redirect_uri", BACK)
                    .appendQueryParameter("response_type", "code")
                    .appendQueryParameter("code_challenge", challenge)
                    .appendQueryParameter("code_challenge_method", "S256")
                    .appendQueryParameter("state", state)
                    .appendQueryParameter("prompt", "select_tone")
                    .appendQueryParameter("gears", gears)
                    .appendQueryParameter("format", "nam")
                    .appendQueryParameter("architecture", "2")
                    .appendQueryParameter("menubar", "true").build();
            Intent i = new Intent(Intent.ACTION_VIEW, u);
            // a Custom Tab: the phone's browser, opened over Keystone, with its own sign-ins
            Bundle b = new Bundle();
            b.putBinder("android.support.customtabs.extra.SESSION", null);
            i.putExtras(b);
            i.putExtra("android.support.customtabs.extra.TOOLBAR_COLOR", 0xFF0F1218);
            ctx.startActivity(i);
        } catch (Exception e) { problem("This phone has no browser to open TONE3000 with"); }
    }

    /** True when this was TONE3000 coming back. */
    boolean take(Uri u) {
        if (u == null || !"keystone".equals(u.getScheme()) || !"tone3000".equals(u.getHost())) return false;
        final String code = u.getQueryParameter("code"), state = u.getQueryParameter("state"), id = u.getQueryParameter("tone_id"), error = u.getQueryParameter("error");
        final boolean canceled = "true".equals(u.getQueryParameter("canceled"));
        run(() -> {
            String mine = prefs.getString("state", null), verifier = prefs.getString("verifier", null);
            if (mine == null || !mine.equals(state)) return;   // not something Keystone asked for
            prefs.edit().remove("state").remove("verifier").apply();
            if (error != null) throw new Said("TONE3000 couldn't sign you in (" + error + ")");
            if (code != null && verifier != null) {
                keep(token("grant_type=authorization_code&code=" + Uri.encode(code) + "&code_verifier=" + Uri.encode(verifier) + "&redirect_uri=" + Uri.encode(BACK)));
                try {
                    JSONObject me = get("user");
                    me = me.optJSONObject("data") != null ? me.getJSONObject("data") : me;
                    prefs.edit().putString("user", new JSONObject().put("username", me.optString("username")).put("avatar", web(me.optString("avatar_url"))).toString()).apply();
                } catch (Exception ignored) { }   // only for your name in the corner
            }
            post(status());
            if (id != null && !canceled) load(id);
        });
        return true;
    }

    // ---------------------------------------------------------------- tokens
    private void keep(JSONObject t) throws Exception {
        prefs.edit().putString("access", t.getString("access_token")).putString("refresh", t.optString("refresh_token", prefs.getString("refresh", "")))
                .putLong("until", System.currentTimeMillis() + 1000L * t.optLong("expires_in", 3600)).apply();
    }

    private JSONObject token(String form) throws Exception {
        HttpURLConnection c = open(API + "oauth/token");
        c.setRequestMethod("POST");
        c.setDoOutput(true);
        c.setRequestProperty("Content-Type", "application/x-www-form-urlencoded");
        try (OutputStream o = c.getOutputStream()) { o.write((form + "&client_id=" + Uri.encode(KEY)).getBytes("UTF-8")); }
        int code = c.getResponseCode();
        if (code == 400 || code == 401) {
            c.disconnect();
            prefs.edit().remove("access").remove("refresh").remove("until").apply();
            post(status());
            throw new Said("TONE3000 needs you to sign in again");
        }
        if (code != 200) { c.disconnect(); throw new Said("TONE3000 said " + code + ". Try again in a minute"); }
        return new JSONObject(text(c));
    }

    private String access(boolean fresh) throws Exception {
        String refresh = prefs.getString("refresh", null);
        if (refresh == null) throw new Said("Sign in to TONE3000 first");
        if (fresh || System.currentTimeMillis() > prefs.getLong("until", 0) - 60000)
            keep(token("grant_type=refresh_token&refresh_token=" + Uri.encode(refresh)));
        return prefs.getString("access", "");
    }

    private HttpURLConnection authed(String url) throws Exception {
        // the sign-in only ever goes to TONE3000 itself
        String host = Uri.parse(url).getHost();
        if (!url.startsWith("https://") || host == null || !(host.equals("tone3000.com") || host.endsWith(".tone3000.com"))) throw new Said("That capture isn't on TONE3000");
        for (int go = 0; ; go++) {
            HttpURLConnection c = open(url);
            c.setRequestProperty("Authorization", "Bearer " + access(go > 0));
            int code = c.getResponseCode();
            if (code == 200) return c;
            c.disconnect();
            if (code == 401 && go == 0) continue;
            throw new Said(code == 404 || code == 403 ? "TONE3000 won't share that one. It may be private or gone" : code == 429 ? "That's a lot of browsing. Give TONE3000 a minute" : "TONE3000 said " + code + ". Try again in a minute");
        }
    }

    private JSONObject get(String path) throws Exception { return new JSONObject(text(authed(API + path))); }

    private static HttpURLConnection open(String url) throws Exception {
        HttpURLConnection c = Updater.open(url);
        c.setConnectTimeout(12000);
        c.setReadTimeout(25000);
        c.setRequestProperty("User-Agent", "Keystone");
        return c;
    }

    private static String text(HttpURLConnection c) throws Exception {
        try (InputStream in = c.getInputStream()) {
            ByteArrayOutputStream b = new ByteArrayOutputStream();
            FileSender.copy(in, b, 8L << 20);
            return b.toString("UTF-8");
        } finally { c.disconnect(); }
    }

    // ---------------------------------------------------------------- tones
    void list(String which) {
        if (!which.matches("favorited|downloaded|created|trending")) return;
        run(() -> {
            JSONArray got = get("tones/" + which + (which.equals("trending") ? "" : "?page_size=60")).optJSONArray("data"), out = new JSONArray();
            for (int i = 0; got != null && i < got.length(); i++) {
                JSONObject t = got.getJSONObject(i);
                String gear = t.optString("gear");
                // what an amp block can load
                if (!t.optString("format", "nam").equals("nam") || !(gear.equals("amp") || gear.equals("amp-cab") || gear.equals("full-rig"))) continue;
                out.put(brief(t));
            }
            post(new JSONObject().put("t", "list").put("which", which).put("tones", out));
        });
    }

    void openTone(String id) { run(() -> load(id)); }

    private void load(String id) throws Exception {
        if (!id.matches("[A-Za-z0-9-]+")) return;
        post(new JSONObject().put("t", "opening"));
        JSONObject t = get("tones/" + id);
        t = t.optJSONObject("data") != null ? t.getJSONObject("data") : t;
        JSONArray models = null;
        for (String a : new String[] { "2", "1", "custom" }) {   // the newest kind first
            models = get("models?tone_id=" + id + "&page_size=100&architecture=" + a).optJSONArray("data");
            if (models != null && models.length() > 0) break;
        }
        JSONObject o = brief(t);
        JSONArray list = new JSONArray();
        for (int i = 0; models != null && i < models.length(); i++) {
            JSONObject m = models.getJSONObject(i);
            if (m.optString("model_url").isEmpty()) continue;
            String name = m.optString("name", "Capture " + (i + 1));
            list.put(new JSONObject().put("id", m.optString("id")).put("name", name.replaceAll("(?i)\\.nam$", "")).put("file", fileFor(name, o)).put("url", m.getString("model_url")));
        }
        o.put("models", list);
        tone = o;
        JSONObject shown = new JSONObject(o.toString());
        for (int i = 0; i < list.length(); i++) shown.getJSONArray("models").getJSONObject(i).remove("url");
        post(new JSONObject().put("t", "tone").put("tone", shown));
    }

    // the same name from two makers: the second one says whose it is
    private String fileFor(String name, JSONObject t) {
        String n = FileSender.plain(name.toLowerCase().endsWith(".nam") ? name : name + ".nam");
        JSONObject had = credits().optJSONObject(n);
        if (had != null && !had.optString("id").equals(t.optString("id"))) n = FileSender.plain(n.substring(0, n.length() - 4) + " by " + t.optString("by") + ".nam");
        return n;
    }

    private static JSONObject brief(JSONObject t) throws Exception {
        JSONObject u = t.optJSONObject("user");
        JSONArray im = t.optJSONArray("images");
        String about = t.isNull("description") ? "" : t.optString("description");
        return new JSONObject().put("id", t.optString("id")).put("title", t.optString("title")).put("gear", t.optString("gear")).put("format", t.optString("format", "nam"))
                .put("by", u != null ? u.optString("username") : "").put("avatar", u != null ? web(u.optString("avatar_url")) : "")
                .put("image", im != null && im.length() > 0 ? web(im.optString(0)) : "").put("license", t.optString("license")).put("url", web(t.optString("url")))
                .put("count", t.optInt("models_count")).put("about", about.length() > 400 ? about.substring(0, 400) + "..." : about);
    }

    private static String web(String u) { return u == null ? "" : u.startsWith("https://") ? u : u.startsWith("/") ? SITE + u : ""; }

    // ---------------------------------------------------------------- one model, to Keystone
    void send(String model) {
        run(() -> {
            JSONObject t = tone, m = null;
            JSONArray list = t != null ? t.optJSONArray("models") : null;
            for (int i = 0; list != null && i < list.length(); i++) if (list.getJSONObject(i).optString("id").equals(model)) m = list.getJSONObject(i);
            if (m == null) throw new Said("Pick that tone again on TONE3000");
            File dir = new File(ctx.getCacheDir(), "tone3000");
            dir.mkdirs();
            File f = new File(dir, m.getString("file"));
            HttpURLConnection c = authed(m.getString("url"));
            try (InputStream in = c.getInputStream(); OutputStream o = new FileOutputStream(f)) { FileSender.copy(in, o, 50L << 20); }
            finally { c.disconnect(); }
            try (InputStream in = new FileInputStream(f)) { if (in.read() != '{') { f.delete(); throw new Said("TONE3000 didn't send a capture. Try again"); } }

            // its credit stays with it, picture and all, for when there's no internet
            JSONObject all = credits(), k = new JSONObject(t.toString());
            k.remove("models"); k.remove("about"); k.remove("count");
            k.put("model", model).put("picture", picture(t.optString("id"), t.optString("image")));
            all.put(m.getString("file"), k);
            prefs.edit().putString("credits", all.toString()).apply();
            post(status());
            files.again(m.getString("file"));
            files.add(Collections.singletonList(Uri.fromFile(f)));
        });
    }

    private String picture(String id, String url) {
        if (url.isEmpty()) return "";
        File dir = new File(ctx.getFilesDir(), "tones");
        dir.mkdirs();
        File f = new File(dir, id.replaceAll("[^A-Za-z0-9-]", "") + ".img");
        if (f.length() == 0) {
            try {
                HttpURLConnection c = open(url);   // a plain picture: no sign-in goes with it
                try (InputStream in = c.getInputStream(); OutputStream o = new FileOutputStream(f)) { FileSender.copy(in, o, 6L << 20); }
                finally { c.disconnect(); }
            } catch (Exception e) { f.delete(); return ""; }
        }
        return Uri.fromFile(f).toString();
    }

    private static String random(int bytes) { byte[] b = new byte[bytes]; new SecureRandom().nextBytes(b); return url64(b); }
    private static String url64(byte[] b) { return Base64.encodeToString(b, Base64.URL_SAFE | Base64.NO_WRAP | Base64.NO_PADDING); }
}
