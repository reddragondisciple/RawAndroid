# Keep JNI-accessed classes and members.
-keep class ru.rawandroid.native.RawNative { *; }
-keepclasseswithmembernames class * {
    native <methods>;
}
