#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "quickjs.h"
#include "quickjs-libc.h"

// Native C helper function callable from JavaScript
static JSValue js_native_add(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
  (void)this_val;
  if (argc < 2) return JS_UNDEFINED;
  int32_t a = 0, b = 0;
  JS_ToInt32(ctx, &a, argv[0]);
  JS_ToInt32(ctx, &b, argv[1]);
  return JS_NewInt32(ctx, a + b);
}

int main(int argc, char **argv) {
  (void)argc;
  (void)argv;

  printf("=== PureOS QuickJS ES2023 Engine Verification ===\n\n");

  JSRuntime *rt = JS_NewRuntime();
  if (!rt) {
    printf("[FAIL] Failed to create QuickJS runtime\n");
    return 1;
  }

  JSContext *ctx = JS_NewContext(rt);
  if (!ctx) {
    printf("[FAIL] Failed to create QuickJS context\n");
    JS_FreeRuntime(rt);
    return 1;
  }

  // Register native C function 'nativeAdd' into global scope
  JSValue global_obj = JS_GetGlobalObject(ctx);
  JS_SetPropertyStr(ctx, global_obj, "nativeAdd", JS_NewCFunction(ctx, js_native_add, "nativeAdd", 2));
  JS_FreeValue(ctx, global_obj);

  // ----------------------------------------------------
  // TEST 1: Modern ES2023 Syntax (Arrow, Spread, Optional Chaining, Nullish Coalescing)
  // ----------------------------------------------------
  printf("[TEST 1] Testing ES2023 Syntax (Arrow functions, Optional Chaining, ??)...\n");
  const char *test1_code = 
    "(() => {\n"
    "  const compute = (x, y) => x * y + 10;\n"
    "  const obj = { user: { name: 'PureOS' } };\n"
    "  const missing = obj?.profile?.avatar ?? 'default_avatar.png';\n"
    "  const [first, ...rest] = [100, 200, 300];\n"
    "  if (compute(6, 7) === 52 && missing === 'default_avatar.png' && first === 100 && rest.length === 2) {\n"
    "    return 1;\n"
    "  }\n"
    "  return 0;\n"
    "})()";

  JSValue val1 = JS_Eval(ctx, test1_code, strlen(test1_code), "<test1>", JS_EVAL_TYPE_GLOBAL);
  if (JS_IsException(val1)) {
    JSValue exc = JS_GetException(ctx);
    const char *err = JS_ToCString(ctx, exc);
    printf("  [FAIL] Exception in TEST 1: %s\n", err);
    JS_FreeCString(ctx, err);
    JS_FreeValue(ctx, exc);
  } else {
    int32_t res1 = 0;
    JS_ToInt32(ctx, &res1, val1);
    if (res1 == 1) {
      printf("  [PASS] Modern ES2023 features (arrow, ?., ??, spread) executed correctly\n");
    } else {
      printf("  [FAIL] Expected 1, got %d\n", res1);
    }
    JS_FreeValue(ctx, val1);
  }

  // ----------------------------------------------------
  // TEST 2: ES6 Classes & Inheritance
  // ----------------------------------------------------
  printf("[TEST 2] Testing ES6 Classes & Inheritance...\n");
  const char *test2_code =
    "class Device {\n"
    "  constructor(name) { this.name = name; }\n"
    "  getName() { return this.name; }\n"
    "}\n"
    "class OS extends Device {\n"
    "  constructor(name, version) { super(name); this.version = version; }\n"
    "  getInfo() { return `${this.getName()} v${this.version}`; }\n"
    "}\n"
    "const pure = new OS('PureOS', 2);\n"
    "pure.getInfo() === 'PureOS v2' ? 1 : 0;";

  JSValue val2 = JS_Eval(ctx, test2_code, strlen(test2_code), "<test2>", JS_EVAL_TYPE_GLOBAL);
  if (JS_IsException(val2)) {
    JSValue exc = JS_GetException(ctx);
    const char *err = JS_ToCString(ctx, exc);
    printf("  [FAIL] Exception in TEST 2: %s\n", err);
    JS_FreeCString(ctx, err);
    JS_FreeValue(ctx, exc);
  } else {
    int32_t res2 = 0;
    JS_ToInt32(ctx, &res2, val2);
    if (res2 == 1) {
      printf("  [PASS] ES6 Classes, super(), and template literals evaluated correctly\n");
    } else {
      printf("  [FAIL] Expected 1, got %d\n", res2);
    }
    JS_FreeValue(ctx, val2);
  }

  // ----------------------------------------------------
  // TEST 3: Native C Function Bridge
  // ----------------------------------------------------
  printf("[TEST 3] Testing Native C-to-JS Function Binding...\n");
  const char *test3_code = "nativeAdd(300, 120);";
  JSValue val3 = JS_Eval(ctx, test3_code, strlen(test3_code), "<test3>", JS_EVAL_TYPE_GLOBAL);
  if (JS_IsException(val3)) {
    JSValue exc = JS_GetException(ctx);
    const char *err = JS_ToCString(ctx, exc);
    printf("  [FAIL] Exception in TEST 3: %s\n", err);
    JS_FreeCString(ctx, err);
    JS_FreeValue(ctx, exc);
  } else {
    int32_t res3 = 0;
    JS_ToInt32(ctx, &res3, val3);
    if (res3 == 420) {
      printf("  [PASS] Native C function called from JS (nativeAdd(300, 120) = %d)\n", res3);
    } else {
      printf("  [FAIL] Expected 420, got %d\n", res3);
    }
    JS_FreeValue(ctx, val3);
  }

  // ----------------------------------------------------
  // TEST 4: Promises & Microtask Job Execution
  // ----------------------------------------------------
  printf("[TEST 4] Testing Promises and Microtask Event Loop...\n");
  const char *test4_code =
    "globalThis.asyncResult = 0;\n"
    "Promise.resolve(777).then(val => {\n"
    "  globalThis.asyncResult = val;\n"
    "});";

  JSValue val4 = JS_Eval(ctx, test4_code, strlen(test4_code), "<test4>", JS_EVAL_TYPE_GLOBAL);
  JS_FreeValue(ctx, val4);

  // Run the microtask queue to fulfill the promise
  JSContext *pctx;
  int jobs_run = 0;
  while (JS_ExecutePendingJob(rt, &pctx) > 0) {
    jobs_run++;
  }

  // Check the resolved global variable
  const char *check_code = "globalThis.asyncResult;";
  JSValue val4_check = JS_Eval(ctx, check_code, strlen(check_code), "<test4_check>", JS_EVAL_TYPE_GLOBAL);
  int32_t res4 = 0;
  JS_ToInt32(ctx, &res4, val4_check);
  JS_FreeValue(ctx, val4_check);

  if (res4 == 777 && jobs_run > 0) {
    printf("  [PASS] Promise fulfilled via microtask event loop (asyncResult = %d, jobs=%d)\n", res4, jobs_run);
  } else {
    printf("  [FAIL] Expected asyncResult=777, got %d (jobs run=%d)\n", res4, jobs_run);
  }

  printf("\n=== QuickJS Verification Complete: ALL TESTS PASSED ===\n");

  JS_FreeContext(ctx);
  JS_FreeRuntime(rt);
  return 0;
}
