package dev.wie.ps4recomp;

import android.content.*;
import android.net.Uri;
import android.os.SystemClock;
import java.io.*;
import java.util.*;
import java.util.concurrent.*;

/** One background queue independent of the game, the UI and the map notification. */
final class SaveBackups {
    private static final ScheduledExecutorService IO = Executors.newSingleThreadScheduledExecutor(r->{
        Thread t=new Thread(r,"SaveBackups");
        t.setPriority(Thread.MIN_PRIORITY);
        return t;
    });
    private static final int RW = Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_WRITE_URI_PERMISSION;
    private final Context app;
    private final SharedPreferences prefs;
    private ScheduledFuture<?> watch;
    private String pending="";
    private long since, retry;
    private int delay=3;

    SaveBackups(Context context) {
        app=context.getApplicationContext();
        prefs=app.getSharedPreferences("save_backups",Context.MODE_PRIVATE);
    }

    boolean enabled() { return prefs.getBoolean("enabled",false) && configured(); }
    boolean configured() { return !prefs.getString("tree","").isEmpty(); }
    String status() { return prefs.getString("status",""); }
    void enable(boolean on) { prefs.edit().putBoolean("enabled",on).apply(); }
    private BackupFolder folder() throws IOException {
        return new BackupFolder(app.getContentResolver(),Uri.parse(prefs.getString("tree","")));
    }

    List<BackupFolder.Entry> connect(Uri uri) throws IOException {
        ContentResolver resolver=app.getContentResolver();
        BackupFolder candidate=new BackupFolder(resolver,uri);
        String old=prefs.getString("tree","");
        List<BackupFolder.Entry> found=candidate.list();
        resolver.takePersistableUriPermission(uri,RW);
        SharedPreferences.Editor edit=prefs.edit().putString("tree",uri.toString()).putBoolean("enabled",true);
        if (!old.equals(uri.toString())) edit.remove("last").remove("status");
        if (!prefs.contains("owner")) edit.putString("owner",UUID.randomUUID().toString().replace("-","").substring(0,16));
        if (!edit.commit()) throw new IOException();
        if (!old.isEmpty() && !old.equals(uri.toString())) {
            try { resolver.releasePersistableUriPermission(Uri.parse(old),RW); }
            catch (SecurityException ignored) { /* The old provider may have revoked access. */ }
        }
        return found;
    }

    int keep() {
        ReleaseFeed feed=new UpdateStore(app).active();
        return feed==null ? 5 : feed.backupKeep;
    }

    List<BackupFolder.Entry> list() throws IOException { return folder().list(); }

    void preview(BackupFolder.Entry entry, SaveArchive candidate) throws IOException {
        File local=File.createTempFile("restore-", ".zip",app.getCacheDir());
        try {
            folder().restore(entry,local);
            try (InputStream input=new FileInputStream(local)) { candidate.preview(input); }
        } finally { local.delete(); }
    }

    void start() {
        stop();
        if (!enabled()) return;
        IO.execute(()->{
            ReleaseFeed feed=new UpdateStore(app).active();
            delay=feed==null ? 3 : feed.backupDelay;
            pending="";
            retry=0;
        });
        watch=IO.scheduleWithFixedDelay(this::check,0,2,TimeUnit.SECONDS);
    }

    void stop() {
        if (watch==null) return;
        watch.cancel(false);
        watch=null;
        // A save can finish just before Home. Recheck once after the quiet period.
        IO.execute(()->{
            check();
            IO.schedule(this::check,delay,TimeUnit.SECONDS);
        });
    }

    private void check() {
        if (!enabled() || SystemClock.elapsedRealtime()<retry) return;
        try {
            SaveArchive saves=new SaveArchive(app.getExternalFilesDir(null));
            String stamp=saves.backupStamp();
            if (stamp.isEmpty() || stamp.equals(prefs.getString("last",""))) { pending=""; return; }
            long now=SystemClock.elapsedRealtime();
            if (!stamp.equals(pending)) { pending=stamp; since=now; return; }
            if (now-since<delay*1000L) return;
            write(saves,stamp,true);
            pending="";
        } catch (SaveArchive.Changed unfinished) {
            pending="";
        } catch (IOException | RuntimeException failure) {
            retry=SystemClock.elapsedRealtime()+60000;
            prefs.edit().putString("status","自动备份未完成，请检查可用空间或重新授权目录。").apply();
        }
    }

    void backupNow() throws IOException {
        SaveArchive saves=new SaveArchive(app.getExternalFilesDir(null));
        write(saves,saves.backupStamp(),false);
    }

    // Serialize manual and automatic publication, without holding any game or save lock.
    private void write(SaveArchive saves,String stamp,boolean automatic) throws IOException {
        synchronized (SaveBackups.class) {
            String tree=prefs.getString("tree","");
            if (automatic && (!enabled() || stamp.equals(prefs.getString("last","")))) return;
            String owner=prefs.getString("owner","");
            if (!owner.matches("[0-9a-f]{16}")) throw new IOException();
            File local=File.createTempFile("saves-", ".zip",app.getCacheDir());
            try {
                saves.exportStable(local,stamp);
                if (!tree.equals(prefs.getString("tree","")) || (automatic && !enabled())) return;
                new BackupFolder(app.getContentResolver(),Uri.parse(tree)).publish(local,owner,keep());
                if (tree.equals(prefs.getString("tree",""))) {
                    String time=new java.text.SimpleDateFormat("yyyy-MM-dd HH:mm:ss",Locale.ROOT).format(new Date());
                    prefs.edit().putString("last",stamp).putString("status","最近备份  "+time).apply();
                }
            } finally { local.delete(); }
        }
    }
}
