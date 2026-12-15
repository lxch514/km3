# protobuf-lite uses generated metadata and reflective message field access.
-keep class * extends com.google.protobuf.GeneratedMessageLite { *; }
-keepclassmembers class * extends com.google.protobuf.GeneratedMessageLite { <fields>; }
-dontwarn org.codehaus.mojo.animal_sniffer.IgnoreJRERequirement
