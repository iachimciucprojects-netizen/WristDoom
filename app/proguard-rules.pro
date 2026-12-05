# JNI entry points are looked up by name from libwristdoom.so.
-keepclasseswithmembernames class com.wristdoom.Engine {
    native <methods>;
}
