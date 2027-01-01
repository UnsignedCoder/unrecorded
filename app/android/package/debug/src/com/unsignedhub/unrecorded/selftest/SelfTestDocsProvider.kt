package com.unsignedhub.unrecorded.selftest

import android.content.ContentProvider
import android.content.ContentValues
import android.database.Cursor
import android.net.Uri
import android.os.ParcelFileDescriptor
import java.io.File
import java.io.FileNotFoundException

/**
 * Debug builds only, not exported: hands the WebView self-test's cookies.txt files out as
 * content:// URIs, the way the system picker does (ADR-0348). Read-only; names are plain file names
 * inside cacheDir/selftest-docs, nothing else.
 */
class SelfTestDocsProvider : ContentProvider() {
    override fun onCreate() = true

    override fun openFile(uri: Uri, mode: String): ParcelFileDescriptor {
        val name = uri.lastPathSegment ?: throw FileNotFoundException()
        if (mode != "r" || !name.matches(Regex("[a-z0-9-]+\\.txt"))) throw FileNotFoundException()
        val file = File(File(context!!.cacheDir, DIR), name)
        if (!file.isFile) throw FileNotFoundException()
        return ParcelFileDescriptor.open(file, ParcelFileDescriptor.MODE_READ_ONLY)
    }

    override fun getType(uri: Uri) = "text/plain"
    override fun query(uri: Uri, projection: Array<out String>?, selection: String?, selectionArgs: Array<out String>?, sortOrder: String?): Cursor? = null
    override fun insert(uri: Uri, values: ContentValues?): Uri? = null
    override fun delete(uri: Uri, selection: String?, selectionArgs: Array<out String>?) = 0
    override fun update(uri: Uri, values: ContentValues?, selection: String?, selectionArgs: Array<out String>?) = 0

    companion object {
        const val DIR = "selftest-docs"
        const val AUTHORITY = "com.unsignedhub.unrecorded.selftest.docs"
        fun uri(name: String): Uri = Uri.parse("content://$AUTHORITY/$name")
    }
}
