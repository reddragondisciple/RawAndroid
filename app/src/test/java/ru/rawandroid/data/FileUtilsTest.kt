package ru.rawandroid.data

import org.junit.Assert.assertEquals
import org.junit.Test

class FileUtilsTest {
    @Test
    fun baseNameStripsOnlyLastExtension() {
        assertEquals("IMG_0483_raw", FileUtils.baseName("IMG_0483_raw.CR3"))
        assertEquals("photo.v2", FileUtils.baseName("photo.v2.NEF"))
        assertEquals("noext", FileUtils.baseName("noext"))
        assertEquals("image", FileUtils.baseName(".hidden"))
        assertEquals("image", FileUtils.baseName(""))
    }

    @Test
    fun sanitizeReplacesIllegalCharacters() {
        assertEquals("a_b_c", FileUtils.sanitizeFileName("a/b:c"))
        assertEquals("photo (1)", FileUtils.sanitizeFileName("photo (1)"))
        assertEquals("image", FileUtils.sanitizeFileName("   "))
    }
}
