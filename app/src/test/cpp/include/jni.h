/* Host stand-in: the export headers only name these types. */
#pragma once
#include <stdint.h>
#define JNIEXPORT
#define JNICALL
typedef struct JNIEnv_ JNIEnv;
typedef void *jobject, *jclass, *jstring, *jintArray, *jlongArray, *jobjectArray;
typedef int32_t jint;
typedef int64_t jlong;
typedef float jfloat;
typedef uint8_t jboolean;
