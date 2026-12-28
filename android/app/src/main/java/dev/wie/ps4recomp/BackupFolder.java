package dev.wie.ps4recomp;

import android.content.ContentResolver;
import android.database.Cursor;
import android.net.Uri;
import android.provider.DocumentsContract;
import android.provider.DocumentsContract.Document;
import java.io.*;
import java.security.*;
import java.util.*;

/** A user-selected SAF tree. Publish only after a byte-for-byte readback. */
final class BackupFolder {
    private final ContentResolver resolver;
    private final Uri tree;
    private static final String PREFIX = "MoonDwellers-auto-";
    static final class Entry {
        final String name;
        final Uri uri;
        Entry(String name, Uri uri) { this.name=name; this.uri=uri; }
        long timestamp() { return Long.parseLong(name.substring(PREFIX.length(),PREFIX.length()+13)); }
        String hash() { return name.substring(name.length()-68,name.length()-4); }
    }

    BackupFolder(ContentResolver resolver, Uri tree) throws IOException {
        if (tree==null || !"content".equals(tree.getScheme()) || !DocumentsContract.isTreeUri(tree))
            throw new IOException("Select a folder");
        String id = DocumentsContract.getTreeDocumentId(tree).toLowerCase(Locale.ROOT);
        String path = "/" + id.substring(id.indexOf(':')+1) + "/";
        if (path.contains("/android/data/") || path.contains("/android/obb/")
                || path.contains("/android/media/") || path.equals("//"))
            throw new IOException("App storage is not a backup destination");
        this.resolver=resolver;
        this.tree=tree;
    }

    List<Entry> list() throws IOException {
        String root = DocumentsContract.getTreeDocumentId(tree);
        List<Entry> files = new ArrayList<>();
        Uri children = DocumentsContract.buildChildDocumentsUriUsingTree(tree,root);
        try (Cursor c=resolver.query(children,new String[]{Document.COLUMN_DOCUMENT_ID,
                Document.COLUMN_DISPLAY_NAME,Document.COLUMN_MIME_TYPE},null,null,null)) {
            if (c==null || c.getExtras().getBoolean(DocumentsContract.EXTRA_LOADING)) throw new IOException();
            while (c.moveToNext()) {
                String name=c.getString(1);
                if (name!=null && name.matches(PREFIX+"[0-9]{13}-[a-f0-9]{16}-[a-f0-9]{64}\\.zip")
                        && !Document.MIME_TYPE_DIR.equals(c.getString(2)))
                    files.add(new Entry(name,DocumentsContract.buildDocumentUriUsingTree(tree,c.getString(0))));
            }
        }
        files.sort((a,b)->b.name.compareTo(a.name));
        return files;
    }

    private static String transfer(InputStream in, OutputStream out) throws IOException {
        if (in==null) throw new IOException();
        MessageDigest hash;
        try { hash=MessageDigest.getInstance("SHA-256"); }
        catch (NoSuchAlgorithmException e) { throw new IOException(e); }
        byte[] data=new byte[65536];
        long total=0;
        for (int size; (size=in.read(data))!=-1;) {
            if ((total+=size)>(65L<<20) || Thread.currentThread().isInterrupted()) throw new IOException();
            hash.update(data,0,size);
            if (out!=null) out.write(data,0,size);
        }
        if (total==0) throw new IOException();
        return String.format(Locale.ROOT,"%064x",new java.math.BigInteger(1,hash.digest()));
    }

    void restore(Entry entry, File local) throws IOException {
        try (InputStream in=resolver.openInputStream(entry.uri); OutputStream out=new FileOutputStream(local)) {
            if (!transfer(in,out).equals(entry.hash())) throw new IOException("Changed backup");
        }
    }

    void publish(File source, String owner, int keep) throws IOException {
        Uri parent=DocumentsContract.buildDocumentUriUsingTree(tree,DocumentsContract.getTreeDocumentId(tree));
        Uri tmp=DocumentsContract.createDocument(resolver,parent,"application/octet-stream",
                ".moon-"+UUID.randomUUID()+".part");
        if (tmp==null) throw new IOException();
        Uri saved;
        String name;
        try {
            String hash;
            try (InputStream in=new FileInputStream(source); OutputStream out=resolver.openOutputStream(tmp,"wt")) {
                if (out==null) throw new IOException();
                hash=transfer(in,out);
            }
            try (InputStream in=resolver.openInputStream(tmp)) {
                if (!hash.equals(transfer(in,null))) throw new IOException("Short backup");
            }
            name=PREFIX+System.currentTimeMillis()+"-"+owner+"-"+hash+".zip";
            saved=DocumentsContract.renameDocument(resolver,tmp,name);
            if (saved==null) throw new IOException();
        } catch (IOException | RuntimeException failure) {
            try { DocumentsContract.deleteDocument(resolver,tmp); }
            catch (IOException | RuntimeException ignored) { /* A partial file is never offered. */ }
            throw failure;
        }
        List<Entry> entries=list();
        if (entries.stream().noneMatch(e->e.name.equals(name) && e.uri.equals(saved)))
            throw new IOException("Provider changed the backup name");
        // Other installations and manual exports are never rotation candidates.
        int retained=1;
        for (Entry e : entries) {
            if (!e.name.contains("-"+owner+"-") || e.uri.equals(saved)) continue;
            if (retained++>=keep && !DocumentsContract.deleteDocument(resolver,e.uri))
                throw new IOException("Cannot rotate");
        }
    }
}
