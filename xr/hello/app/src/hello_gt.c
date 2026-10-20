/*
 * hello_gt.c — GlassTheater P1a OpenXR hello-world(最小骨架)
 *
 * 目标(docs/10 §4.2 P1a):手机自带传感器(accel+gyro,由 Monado 上游 android_device
 * 融合)驱动一个旋转 cube,合成画面经 Monado 合成器悬浮窗落在手机屏(display 0,
 * comp_window_android.c 上游硬编码 display_id=0)。不写传感器代码、不碰眼镜。
 *
 * 形态:android.app.NativeActivity 直接绑本 so(manifest android:hasCode="false"),
 * 零 Java;图形走 XR_KHR_opengl_es_enable 的 GL-texture swapchain 路径(hello_xr
 * OpenGLES 插件同款),不依赖 XR_KHR_android_surface_swapchain。
 *
 * 头文件依据:/storage/emulated/0/Aicode/Vrglass_re/monado_study/monado/src/external/openxr_includes/openxr/
 * (Monado a6d31c6 vendored,OpenXR 1.1.58)。
 * 状态:结构/枚举名已对照 vendored 头逐一核实;**未做编译与真机验证**(本机无 NDK/clang,
 * 见 xr/hello/README.md 验证状态节)——装机调试期标「P1b」处为预期打磨点。
 *
 * 构建:xr/hello/build_hello_apk.sh(需 NDK r27;链接 -lEGL -lGLESv2|v3 -landroid -llog,
 * 并编译 NDK sources/android/native_app_glue/android_native_app_glue.c)。
 */

#include <android/log.h>
#include <android/native_activity.h>
#include <android_native_app_glue.h>

#include <EGL/egl.h>
#include <GLES2/gl2.h>

#include <math.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <stdlib.h>
#include <string.h>

#define LOG_TAG "hello_gt"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)
#define XR_CHECK(x, msg)                                                                     \
	do {                                                                                     \
		XrResult _r = (x);                                                                   \
		if (XR_FAILED(_r)) {                                                                 \
			/* P1b: 有 instance 后可换 xrResultToString(instance, _r, buf) 出可读串 */         \
			LOGE("%s failed: code %d", msg, (int)_r);                                        \
			return _r;                                                                       \
		}                                                                                    \
	} while (0)

typedef struct Swapchain {
	XrSwapchain handle;
	uint32_t width;
	uint32_t height;
	uint32_t image_count;
	GLuint *images; /* XrSwapchainImageOpenGLESKHR.image */
	GLuint *fbos;
} Swapchain;

typedef struct Engine {
	ANativeActivity *activity;
	EGLDisplay egl_display;
	EGLContext egl_context;
	EGLConfig egl_config;

	XrInstance instance;
	XrSystemId system_id;
	XrSession session;
	XrSpace view_space;
	XrSpace local_space;
	XrEnvironmentBlendMode blend_mode;
	bool session_running;

	XrViewConfigurationView views[2];
	Swapchain eye_swapchains[2];

	GLuint program;
	GLint u_mvp;
	GLint a_pos;
	GLint a_color;
	GLuint vbo;
	GLuint ibo;
	GLuint line_vbo;   /* XR-P2FIX10: 判定标尺线框顶点(GL_LINES) */
	GLint line_count;  /* XR-P2FIX10: 线框顶点总数 */
	bool logged_fov;   /* XR-P2FIX10: FOV/IPD 只打一次 */
	bool logged_mvp;   /* XR-P2FIX13: MVP 数值只打一次(NaN/Inf 自检, 见 mat4_fov_projection 注) */
	float angle;
} Engine;

static Engine g_engine;

/* ---------------------------------------------------------------- 小矩阵库 */

typedef float mat4[16];

static void
mat4_identity(mat4 m)
{
	memset(m, 0, sizeof(mat4));
	m[0] = m[5] = m[10] = m[15] = 1.0f;
}

static void
mat4_mul(mat4 out, const mat4 a, const mat4 b)
{
	mat4 r;
	for (int c = 0; c < 4; c++)
		for (int r_i = 0; r_i < 4; r_i++) {
			float s = 0.0f;
			for (int k = 0; k < 4; k++)
				s += a[k * 4 + r_i] * b[c * 4 + k];
			r[c * 4 + r_i] = s;
		}
	memcpy(out, r, sizeof(mat4));
}

/* XrFovf(弧度, 有符号: angleLeft<0<angleRight, angleDown<0<angleUp)
 * → OpenGL 列主序投影矩阵。
 *
 * XR-P2FIX13(几何全灭根因): 原实现对 angleLeft/angleDown 又取了一次负
 * (l=-tan(angleLeft), b=-tan(angleDown))。CV10 的 FOV 是对称的
 * (实测 L=-0.4145 R=+0.4145 U=+0.4145 D=-0.4145), 取反后 l=+0.44=b',
 * 于是 r-l=0、t-b=0 → m[0]=2/0=Inf、m[8]=0/0=NaN、m[5]=Inf、m[9]=NaN ——
 * 整条 MVP 全是 NaN, 所有顶点被裁掉, 画面只剩清屏底色(0.05,0.05,0.10 的
 * 深蓝), 立方体/标尺全部不可见。同机 Khronos hello_xr 渲染正常, 排除
 * runtime; 本函数是唯一嫌疑。OpenXR 规定 angleLeft/angleDown 本身就是
 * 负值, 直接 tan() 即可, 绝不能再取反。 */
static void
mat4_fov_projection(const XrFovf *fov, float near_z, float far_z, mat4 m)
{
	const float t = tanf(fov->angleUp);
	const float b = tanf(fov->angleDown);
	const float l = tanf(fov->angleLeft);
	const float r = tanf(fov->angleRight);
	mat4_identity(m);
	m[0] = 2.0f / (r - l);
	m[5] = 2.0f / (t - b);
	m[8] = (r + l) / (r - l);
	m[9] = (t + b) / (t - b);
	m[10] = -(far_z + near_z) / (far_z - near_z);
	m[11] = -1.0f;
	m[14] = -(2.0f * far_z * near_z) / (far_z - near_z);
}

/* 单元四元数(XrQuaternionf,w 在前)→ 3x3 旋转,写入 4x4 上角 */
static void
mat4_from_quat_translation(mat4 m, const XrPosef *pose)
{
	const float x = pose->orientation.x, y = pose->orientation.y, z = pose->orientation.z,
	            w = pose->orientation.w;
	mat4_identity(m);
	m[0] = 1 - 2 * (y * y + z * z);
	m[1] = 2 * (x * y + w * z);
	m[2] = 2 * (x * z - w * y);
	m[4] = 2 * (x * y - w * z);
	m[5] = 1 - 2 * (x * x + z * z);
	m[6] = 2 * (y * z + w * x);
	m[8] = 2 * (x * z + w * y);
	m[9] = 2 * (y * z - w * x);
	m[10] = 1 - 2 * (x * x + y * y);
	/* view = R^T * T(-p) */
	const float px = pose->position.x, py = pose->position.y, pz = pose->position.z;
	m[12] = -(m[0] * px + m[4] * py + m[8] * pz);
	m[13] = -(m[1] * px + m[5] * py + m[9] * pz);
	m[14] = -(m[2] * px + m[6] * py + m[10] * pz);
}

/* ---------------------------------------------------------------- GL cube */

static const GLfloat k_cube_vertices[] = {
    /* 位置(±0.5) + 每面颜色 */ /* clang-format off */
    -0.5f, -0.5f,  0.5f, 1.0f, 0.2f, 0.2f,
     0.5f, -0.5f,  0.5f, 1.0f, 0.2f, 0.2f,
     0.5f,  0.5f,  0.5f, 1.0f, 0.2f, 0.2f,
    -0.5f,  0.5f,  0.5f, 1.0f, 0.2f, 0.2f,
    -0.5f, -0.5f, -0.5f, 0.2f, 1.0f, 0.2f,
     0.5f, -0.5f, -0.5f, 0.2f, 1.0f, 0.2f,
     0.5f,  0.5f, -0.5f, 0.2f, 1.0f, 0.2f,
    -0.5f,  0.5f, -0.5f, 0.2f, 1.0f, 0.2f,
    -0.5f, -0.5f, -0.5f, 0.2f, 0.2f, 1.0f,
    -0.5f,  0.5f, -0.5f, 0.2f, 0.2f, 1.0f,
    -0.5f,  0.5f,  0.5f, 0.2f, 0.2f, 1.0f,
    -0.5f, -0.5f,  0.5f, 0.2f, 0.2f, 1.0f,
     0.5f, -0.5f, -0.5f, 1.0f, 1.0f, 0.2f,
     0.5f,  0.5f, -0.5f, 1.0f, 1.0f, 0.2f,
     0.5f,  0.5f,  0.5f, 1.0f, 1.0f, 0.2f,
     0.5f, -0.5f,  0.5f, 1.0f, 1.0f, 0.2f,
     0.5f, -0.5f, -0.5f, 1.0f, 0.2f, 1.0f,
     0.5f, -0.5f,  0.5f, 1.0f, 0.2f, 1.0f,
     0.5f,  0.5f,  0.5f, 1.0f, 0.2f, 1.0f,
     0.5f,  0.5f, -0.5f, 1.0f, 0.2f, 1.0f,
    -0.5f,  0.5f, -0.5f, 0.2f, 1.0f, 1.0f,
    -0.5f,  0.5f,  0.5f, 0.2f, 1.0f, 1.0f,
     0.5f,  0.5f,  0.5f, 0.2f, 1.0f, 1.0f,
     0.5f,  0.5f, -0.5f, 0.2f, 1.0f, 1.0f,
};

static const GLushort k_cube_indices[] = {
    0, 1, 2, 0, 2, 3,      4, 5, 6, 4, 6, 7,      8, 9, 10, 8, 10, 11,
    12, 13, 14, 12, 14, 15, 16, 17, 18, 16, 18, 19, 20, 21, 22, 20, 22, 23,
};

static GLuint
compile_shader(GLenum type, const char *src)
{
	GLuint s = glCreateShader(type);
	glShaderSource(s, 1, &src, NULL);
	glCompileShader(s);
	GLint ok = 0;
	glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
	if (!ok) {
		/* XR-P2FIX11: infoLog 为空时把 GL 错误码和源码也打出来 —— "shader compile: |"
		 * 这种空报错此前完全无法定位(真因是无当前上下文)。 */
		char log[512];
		GLsizei len = 0;
		glGetShaderInfoLog(s, sizeof(log), &len, log);
		if (len <= 0) {
			log[0] = '\0';
		}
		LOGE("shader compile FAILED (type=0x%x, err=0x%x, logLen=%d): %s", (unsigned)type,
		     glGetError(), (int)len, log);
		LOGE("shader src: %s", src);
	}
	return s;
}

static XrResult
init_gl(Engine *e)
{
	/* XR-P2FIX7(hello_gt 黑屏根因): EGL 上下文是 GLES 3.0(ctx_attrs 第 296 行
	 * EGL_CONTEXT_CLIENT_VERSION=3), 但原 shader 用 GLES2 语法(attribute/varying/
	 * gl_FragColor)——GLES3 里这三者已废弃, 编译必失败(实测日志 "shader compile:" 空报),
	 * 立方体画不出, 只剩 glClear 深蓝背景 ≈ 黑屏。改用 GLES3 语法(in/out + #version 300 es)。 */
	const char *vs = "#version 300 es\n"
	                 "in vec3 a_pos; in vec3 a_color; uniform mat4 u_mvp;"
	                 "out vec3 v_color; void main(){ v_color=a_color;"
	                 " gl_Position=u_mvp*vec4(a_pos,1.0); }";
	const char *fs = "#version 300 es\n"
	                 "precision mediump float; in vec3 v_color; out vec4 out_color;"
	                 " void main(){ out_color=vec4(v_color,1.0); }";
	GLuint v = compile_shader(GL_VERTEX_SHADER, vs);
	GLuint f = compile_shader(GL_FRAGMENT_SHADER, fs);
	e->program = glCreateProgram();
	glAttachShader(e->program, v);
	glAttachShader(e->program, f);
	glLinkProgram(e->program);
	e->u_mvp = glGetUniformLocation(e->program, "u_mvp");
	e->a_pos = glGetAttribLocation(e->program, "a_pos");
	e->a_color = glGetAttribLocation(e->program, "a_color");
	{
		GLint linked = 0;
		glGetProgramiv(e->program, GL_LINK_STATUS, &linked);
		if (!linked) {
			char plog[512];
			GLsizei plen = 0;
			glGetProgramInfoLog(e->program, sizeof(plog), &plen, plog);
			LOGE("program link FAILED (err=0x%x, logLen=%d): %s", glGetError(), (int)plen,
			     plen > 0 ? plog : "(empty)");
		} else {
			LOGI("program linked ok (attrib pos=%d col=%d, u_mvp=%d)", (int)e->a_pos,
			     (int)e->a_color, (int)e->u_mvp);
		}
	}

	glGenBuffers(1, &e->vbo);
	glBindBuffer(GL_ARRAY_BUFFER, e->vbo);
	glBufferData(GL_ARRAY_BUFFER, sizeof(k_cube_vertices), k_cube_vertices, GL_STATIC_DRAW);
	glGenBuffers(1, &e->ibo);
	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, e->ibo);
	glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(k_cube_indices), k_cube_indices, GL_STATIC_DRAW);

	/* XR-P2FIX10: 判定标尺线框。5 个同心圆环(直径 0.2/0.5/1/2/5 m)水平摆在地面
	 * (y=0, 圆心在头部前方 z 轴), 每个环由 64 段构成; 再在 z=2m 处放一个
	 * 边长 1m 的正方形绿框(垂直立面)与一个十字线。全部绿色, 头部处于原点,
	 * 环距眼距离 = 直径 → 无论 FOV 对错, 环的"视角大小"恒定 = 该直径的张角,
	 * 人眼可直接判断"眼前 2m 那个 1m 方框是否真的是正方形/是否正好在正前方"。
	 * 不依赖任何数学计算, 纯目视。 */
	enum { RING_SEG = 64 };
	const float ring_diams[5] = { 0.2f, 0.5f, 1.0f, 2.0f, 5.0f };
	const int n_rings = 5;
	const int n_ray = 4;                       /* 横竖 4 条射线(地面方向) */
	const int n_square = 4;                    /* z=2m 方框 4 条边(每边 2 顶点) */
	const int verts_per_ring = RING_SEG * 2;   /* 每环 64 段 × 每段 2 顶点 */
	const int total_verts = n_rings * verts_per_ring + n_ray * 2 + n_square * 2;
	GLfloat *lv = (GLfloat *)calloc((size_t)total_verts * 6, sizeof(GLfloat));
	int w = 0;
	/* 地面圆环: 圆心 (0,0,-d), 半径 d/2, 水平面(XZ) */
	for (int r = 0; r < n_rings; r++) {
		float diam = ring_diams[r];
		float rad = diam * 0.5f;
		float cx = 0.0f, cz = -diam; /* 环中心在眼前 diam 米 */
		for (int i = 0; i < RING_SEG; i++) {
			float a0 = (float)i / (float)RING_SEG * 6.2831853f;
			float a1 = (float)(i + 1) / (float)RING_SEG * 6.2831853f;
			float x0 = cx + cosf(a0) * rad, z0 = cz + sinf(a0) * rad;
			float x1 = cx + cosf(a1) * rad, z1 = cz + sinf(a1) * rad;
			lv[w++] = x0; lv[w++] = 0.0f; lv[w++] = z0;
			lv[w++] = 0.0f; lv[w++] = 1.0f; lv[w++] = 0.0f; /* 绿 */
			lv[w++] = x1; lv[w++] = 0.0f; lv[w++] = z1;
			lv[w++] = 0.0f; lv[w++] = 1.0f; lv[w++] = 0.0f;
		}
	}
	/* 4 条地面射线: 从原点沿 +X/-X/+Z/-Z 各长 5m(判断"正前方/等距"的基准轴) */
	{
		const float L = 5.0f;
		float rays[4][6] = {
		    {0, 0, 0, L, 0, 0}, {0, 0, 0, -L, 0, 0},
		    {0, 0, 0, 0, 0, -L}, {0, 0, 0, 0, 0, L},
		};
		for (int i = 0; i < n_ray; i++) {
			lv[w++] = rays[i][0]; lv[w++] = rays[i][1]; lv[w++] = rays[i][2];
			lv[w++] = 0.3f; lv[w++] = 1.0f; lv[w++] = 0.3f; /* 黄绿 */
			lv[w++] = rays[i][3]; lv[w++] = rays[i][4]; lv[w++] = rays[i][5];
			lv[w++] = 0.3f; lv[w++] = 1.0f; lv[w++] = 0.3f;
		}
	}
	/* z=-2m 处 1m×1m 正方形绿框(垂直 XY 立面, 判断"2m 处 1m 方框是否正方形")。
	 * 4 条边, 每边 2 顶点, 组成闭合方框。亮黄色(区别于绿色圆环)。 */
	{
		const float h = 0.5f, cz = -2.0f;
		const float sq[8][3] = {
		    {-h, -h, cz}, {-h,  h, cz}, {-h,  h, cz}, { h,  h, cz},
		    { h,  h, cz}, { h, -h, cz}, { h, -h, cz}, {-h, -h, cz},
		};
		for (int i = 0; i < 8; i++) {
			lv[w++] = sq[i][0]; lv[w++] = sq[i][1]; lv[w++] = sq[i][2];
			lv[w++] = 1.0f; lv[w++] = 1.0f; lv[w++] = 0.0f; /* 亮黄 */
		}
	}
	e->line_count = total_verts;
	glGenBuffers(1, &e->line_vbo);
	glBindBuffer(GL_ARRAY_BUFFER, e->line_vbo);
	glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)((size_t)total_verts * 6 * sizeof(GLfloat)), lv, GL_STATIC_DRAW);
	free(lv);
	return XR_SUCCESS;
}

/* ---------------------------------------------------------------- OpenXR */

static XrResult
init_loader(Engine *e)
{
	/* XR_KHR_loader_init_android:vendored openxr_platform.h L451,
	 * XrLoaderInitInfoAndroidKHR{applicationVM, applicationContext};native_app_glue 的
	 * activity->vm / activity->clazz 即 VM 与 Context。 */
	PFN_xrInitializeLoaderKHR init_loader = NULL;
	xrGetInstanceProcAddr(XR_NULL_HANDLE, "xrInitializeLoaderKHR", (PFN_xrVoidFunction *)&init_loader);
	if (!init_loader)
		return XR_ERROR_INITIALIZATION_FAILED;
	XrLoaderInitInfoAndroidKHR info = {0};
	info.type = XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR;
	info.applicationVM = e->activity->vm;
	info.applicationContext = e->activity->clazz;
	return init_loader((const XrLoaderInitInfoBaseHeaderKHR *)&info);
}

static XrResult
init_xr(Engine *e)
{
	XR_CHECK(init_loader(e), "xrInitializeLoaderKHR");

	const char *extensions[] = {
	    XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME,   /* GLES 图形绑定 */
	    XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME, /* Android 实例创建 */
	};
	XrInstanceCreateInfo ici = {0};
	ici.type = XR_TYPE_INSTANCE_CREATE_INFO;
	strcpy(ici.applicationInfo.applicationName, "GlassTheater Hello");
	ici.applicationInfo.applicationVersion = 1;
	ici.applicationInfo.apiVersion = XR_CURRENT_API_VERSION;
	ici.enabledExtensionCount = 2;
	ici.enabledExtensionNames = extensions;

	/* XR_KHR_android_create_instance:Android 平台必需,否则 loader 报
	 * "Did not find XrInstanceCreateInfoAndroidKHR in chain"(xrCreateInstance -1)。
	 * VM/Activity 从 native_app_glue 保存的 ANativeActivity 取(onCreate 回调参数)。 */
	XrInstanceCreateInfoAndroidKHR android_ici = {0};
	android_ici.type = XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR;
	android_ici.applicationVM = e->activity->vm;
	android_ici.applicationActivity = e->activity->clazz;
	ici.next = (const void *)&android_ici;
	XR_CHECK(xrCreateInstance(&ici, &e->instance), "xrCreateInstance");

	XrSystemGetInfo sgi = {0};
	sgi.type = XR_TYPE_SYSTEM_GET_INFO;
	sgi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
	XR_CHECK(xrGetSystem(e->instance, &sgi, &e->system_id), "xrGetSystem");

	/* GLES 要求(vendored 头:XrGraphicsRequirementsOpenGLESKHR in openxr_platform.h) */
	PFN_xrGetOpenGLESGraphicsRequirementsKHR get_req = NULL;
	XR_CHECK(xrGetInstanceProcAddr(e->instance, "xrGetOpenGLESGraphicsRequirementsKHR",
	                               (PFN_xrVoidFunction *)&get_req),
	         "GetInstanceProcAddr(GLES requirements)");
	XrGraphicsRequirementsOpenGLESKHR req = {0};
	req.type = XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_ES_KHR;
	XR_CHECK(get_req(e->instance, e->system_id, &req), "GetOpenGLESGraphicsRequirements");

	/* EGL surfaceless(Adreno 支持)。
	 * XR-P2FIX11(黑屏真根因): 这里从来只 createContext 却**从未 eglMakeCurrent** ——
	 * 于是 init_gl() 里所有 GL 调用(glCompileShader/glGenBuffers)都在"没有当前上下文"
	 * 的状态下执行, 全部静默失败: 实测 logcat `shader compile: |`(infoLog 为空是典型的
	 * "无当前上下文"症状), cube 与标尺都画不出, 眼镜屏只剩全黑。
	 * 修法: createContext 后立刻 eglMakeCurrent(surfaceless 用 EGL_NO_SURFACE,
	 * 渲染目标由 XR swapchain 的 FBO 提供, 不需要窗口 surface)。 */
	e->egl_display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
	if (!eglInitialize(e->egl_display, NULL, NULL)) {
		LOGE("eglInitialize failed: 0x%x", eglGetError());
		return XR_ERROR_INITIALIZATION_FAILED;
	}
	const EGLint cfg_attrs[] = {
	    EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
	    EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
	    EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
	    EGL_NONE};
	EGLConfig cfg;
	EGLint n = 0;
	if (!eglChooseConfig(e->egl_display, cfg_attrs, &cfg, 1, &n) || n < 1) {
		LOGE("eglChooseConfig failed: n=%d err=0x%x", n, eglGetError());
		return XR_ERROR_INITIALIZATION_FAILED;
	}
	e->egl_config = cfg;
	const EGLint ctx_attrs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
	e->egl_context = eglCreateContext(e->egl_display, cfg, EGL_NO_CONTEXT, ctx_attrs);
	if (e->egl_context == EGL_NO_CONTEXT) {
		LOGE("eglCreateContext failed: 0x%x", eglGetError());
		return XR_ERROR_INITIALIZATION_FAILED;
	}
	/* ★核心修复: 让上下文成为当前上下文, 否则后续 GL 调用全部无效。 */
	if (!eglMakeCurrent(e->egl_display, EGL_NO_SURFACE, EGL_NO_SURFACE, e->egl_context)) {
		LOGE("eglMakeCurrent failed: 0x%x", eglGetError());
		return XR_ERROR_INITIALIZATION_FAILED;
	}
	LOGI("egl ready: %s | %s | GL_VERSION=%s", eglQueryString(e->egl_display, EGL_VENDOR),
	     eglQueryString(e->egl_display, EGL_VERSION), (const char *)glGetString(GL_VERSION));
	/* 与 runtime 要求的 GLES 版本比对 */
	if ((uint64_t)req.maxApiVersionSupported < XR_MAKE_VERSION(3, 0, 0)) {
		LOGE("runtime GLES max version too low: %lld", (long long)req.maxApiVersionSupported);
		return XR_ERROR_INITIALIZATION_FAILED;
	}

	XrGraphicsBindingOpenGLESAndroidKHR binding = {0};
	binding.type = XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR;
	binding.display = e->egl_display;
	binding.config = e->egl_config;
	binding.context = e->egl_context;

	XrSessionCreateInfo sci = {0};
	sci.type = XR_TYPE_SESSION_CREATE_INFO;
	sci.next = &binding;
	sci.systemId = e->system_id;
	XR_CHECK(xrCreateSession(e->instance, &sci, &e->session), "xrCreateSession");

	/* 参考空间 */
	XrReferenceSpaceCreateInfo rsi = {0};
	rsi.type = XR_TYPE_REFERENCE_SPACE_CREATE_INFO;
	rsi.poseInReferenceSpace.orientation.w = 1.0f;
	rsi.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
	XR_CHECK(xrCreateReferenceSpace(e->session, &rsi, &e->view_space), "view space");
	rsi.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
	XR_CHECK(xrCreateReferenceSpace(e->session, &rsi, &e->local_space), "local space");

	/* 视图配置与 swapchain */
	uint32_t view_count = 2;
	for (uint32_t i = 0; i < 2; i++)
		e->views[i].type = XR_TYPE_VIEW_CONFIGURATION_VIEW; /* 枚举前必须置 type */
	XR_CHECK(xrEnumerateViewConfigurationViews(e->instance, e->system_id,
	                                           XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
	                                           2, &view_count, e->views),
	         "EnumerateViewConfigurationViews");

	/* swapchain 像素格式:两步枚举(0 容量拿数量 → 拿列表),取第一个
	 * (Monado comp 首选格式;P1b:如需 sRGB 可在列表中优选 GL_SRGB8_ALPHA8) */
	uint32_t fmt_count = 0;
	XR_CHECK(xrEnumerateSwapchainFormats(e->session, 0, &fmt_count, NULL),
	         "EnumerateSwapchainFormats(count)");
	int64_t *formats = calloc(fmt_count, sizeof(int64_t));
	uint32_t fmt_got = fmt_count;
	XR_CHECK(xrEnumerateSwapchainFormats(e->session, fmt_count, &fmt_got, formats),
	         "EnumerateSwapchainFormats(list)");
	uint32_t format = (uint32_t)formats[0];
	free(formats);
	for (uint32_t eye = 0; eye < 2; eye++) {
		Swapchain *sw = &e->eye_swapchains[eye];
		XrSwapchainCreateInfo sci2 = {0};
		sci2.type = XR_TYPE_SWAPCHAIN_CREATE_INFO;
		sci2.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
		sci2.format = format;
		sci2.sampleCount = e->views[eye].recommendedSwapchainSampleCount;
		sci2.width = e->views[eye].recommendedImageRectWidth;
		sci2.height = e->views[eye].recommendedImageRectHeight;
		sci2.faceCount = 1;
		sci2.arraySize = 1;
		sci2.mipCount = 1;
		XR_CHECK(xrCreateSwapchain(e->session, &sci2, &sw->handle), "CreateSwapchain");
		sw->width = sci2.width;
		sw->height = sci2.height;
		xrEnumerateSwapchainImages(sw->handle, 0, &sw->image_count, NULL);
		XrSwapchainImageOpenGLESKHR *images =
		    calloc(sw->image_count, sizeof(XrSwapchainImageOpenGLESKHR));
		for (uint32_t i = 0; i < sw->image_count; i++)
			images[i].type = XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR;
		xrEnumerateSwapchainImages(sw->handle, sw->image_count, &sw->image_count,
		                           (XrSwapchainImageBaseHeader *)images);
		sw->images = calloc(sw->image_count, sizeof(GLuint));
		sw->fbos = calloc(sw->image_count, sizeof(GLuint));
		for (uint32_t i = 0; i < sw->image_count; i++) {
			sw->images[i] = (GLuint)images[i].image;
			glGenFramebuffers(1, &sw->fbos[i]);
		}
		free(images);
	}

	/* 混合模式 */
	uint32_t blend_count = 0;
	xrEnumerateEnvironmentBlendModes(e->instance, e->system_id,
	                                 XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 1,
	                                 &blend_count, &e->blend_mode);

	init_gl(e);
	LOGI("xr init ok: system %llu, swapchain %ux%u, blend %d",
	     (unsigned long long)e->system_id, e->eye_swapchains[0].width,
	     e->eye_swapchains[0].height, (int)e->blend_mode);
	return XR_SUCCESS;
}

static void
render_view(Engine *e, uint32_t eye, const XrCompositionLayerProjectionView *layer_view)
{
	Swapchain *sw = &e->eye_swapchains[eye];
	uint32_t idx = 0;
	xrAcquireSwapchainImage(sw->handle, NULL, &idx);
	XrSwapchainImageWaitInfo wait_info = {0};
	wait_info.type = XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO;
	wait_info.timeout = 500000000; /* 500ms */
	xrWaitSwapchainImage(sw->handle, &wait_info);

	glBindFramebuffer(GL_FRAMEBUFFER, sw->fbos[idx]);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, sw->images[idx], 0);
	glViewport(0, 0, (GLsizei)sw->width, (GLsizei)sw->height);
	glClearColor(0.05f, 0.05f, 0.10f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	glEnable(GL_DEPTH_TEST);

	mat4 proj, view, model, rot, vp, mvp;
	mat4_fov_projection(&layer_view->fov, 0.05f, 100.0f, proj);
	mat4_from_quat_translation(view, &layer_view->pose);
	mat4_identity(model);
	mat4_identity(rot);
	/* 自转 cube:绕 Y 轴转 g_angle,摆在眼前 -2m */
	const float c = cosf(e->angle), s = sinf(e->angle);
	rot[0] = c, rot[2] = s, rot[8] = -s, rot[10] = c;
	mat4_mul(model, rot, model);
	model[12] = 0.0f;
	model[13] = 0.0f;
	model[14] = -2.0f;
	mat4_mul(vp, proj, view);
	mat4_mul(mvp, vp, model);

	/* XR-P2FIX13 伴随自检: MVP 一旦含 NaN/Inf, 所有几何会被静默裁掉
	 * (症状恰好是"只剩清屏色"), 只打一次, 回归时一眼定位。 */
	if (!e->logged_mvp) {
		e->logged_mvp = true;
		LOGI("mvp eye0: [0]=%.3f [5]=%.3f [8]=%.3f [9]=%.3f [12]=%.3f [14]=%.3f",
		     mvp[0], mvp[5], mvp[8], mvp[9], mvp[12], mvp[14]);
	}

	glUseProgram(e->program);
	glUniformMatrix4fv(e->u_mvp, 1, GL_FALSE, mvp);
	glBindBuffer(GL_ARRAY_BUFFER, e->vbo);
	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, e->ibo);
	glEnableVertexAttribArray((GLuint)e->a_pos);
	glVertexAttribPointer((GLuint)e->a_pos, 3, GL_FLOAT, GL_FALSE, 6 * sizeof(GLfloat), (const void *)0);
	glEnableVertexAttribArray((GLuint)e->a_color);
	glVertexAttribPointer((GLuint)e->a_color, 3, GL_FLOAT, GL_FALSE, 6 * sizeof(GLfloat),
	                      (const void *)(3 * sizeof(GLfloat)));
	glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, 0);

	/* XR-P2FIX10: 画判定标尺线框。identity model(线框顶点已是世界坐标, 原点=头部),
	 * 复用同一 shader, MVP 直接用 vp(无 model 变换), GL_LINES 线框。 */
	mat4_identity(model);
	mat4_mul(mvp, vp, model);
	glUniformMatrix4fv(e->u_mvp, 1, GL_FALSE, mvp);
	glBindBuffer(GL_ARRAY_BUFFER, e->line_vbo);
	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
	glEnableVertexAttribArray((GLuint)e->a_pos);
	glVertexAttribPointer((GLuint)e->a_pos, 3, GL_FLOAT, GL_FALSE, 6 * sizeof(GLfloat), (const void *)0);
	glEnableVertexAttribArray((GLuint)e->a_color);
	glVertexAttribPointer((GLuint)e->a_color, 3, GL_FLOAT, GL_FALSE, 6 * sizeof(GLfloat),
	                      (const void *)(3 * sizeof(GLfloat)));
	glDrawArrays(GL_LINES, 0, e->line_count);

	xrReleaseSwapchainImage(sw->handle, NULL);
}

static XrResult
frame_loop(Engine *e)
{
	XrFrameState frame_state = {0};
	frame_state.type = XR_TYPE_FRAME_STATE;
	XrFrameWaitInfo wait_info = {0};
	wait_info.type = XR_TYPE_FRAME_WAIT_INFO;
	XR_CHECK(xrWaitFrame(e->session, &wait_info, &frame_state), "xrWaitFrame");
	XrFrameBeginInfo begin_info = {0};
	begin_info.type = XR_TYPE_FRAME_BEGIN_INFO;
	XR_CHECK(xrBeginFrame(e->session, &begin_info), "xrBeginFrame");

	e->angle += 0.01f;

	XrCompositionLayerProjectionView layer_views[2] = {0};
	bool render = e->session_running && frame_state.shouldRender;
	if (render) {
		XrViewState view_state = {0};
		view_state.type = XR_TYPE_VIEW_STATE;
		XrViewLocateInfo vli = {0};
		vli.type = XR_TYPE_VIEW_LOCATE_INFO;
		vli.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
		vli.displayTime = frame_state.predictedDisplayTime;
		vli.space = e->local_space;
		XrView xr_views[2] = {{0}, {0}};
		xr_views[0].type = xr_views[1].type = XR_TYPE_VIEW;
		uint32_t located = 0;
		XR_CHECK(xrLocateViews(e->session, &vli, &view_state, 2, &located, xr_views),
		         "xrLocateViews");
		/* XR-P2FIX10: 只打一次 runtime 报告的单眼 FOV —— "画面大小/距离"的唯一决定量。
		 * 期望 CV10: 半角 23.75°(0.4145 rad), 全视场 47.5°。若明显偏离, 画面就会偏大/偏小。 */
		if (!e->logged_fov && located > 0) {
			const float R2D = 57.29578f;
			LOGI("runtime FOV(eye0 rad): L=%.4f R=%.4f U=%.4f D=%.4f | deg: L=%.2f R=%.2f "
			     "U=%.2f D=%.2f | 全视场 H=%.2f V=%.2f",
			     xr_views[0].fov.angleLeft, xr_views[0].fov.angleRight, xr_views[0].fov.angleUp,
			     xr_views[0].fov.angleDown, xr_views[0].fov.angleLeft * R2D,
			     xr_views[0].fov.angleRight * R2D, xr_views[0].fov.angleUp * R2D,
			     xr_views[0].fov.angleDown * R2D,
			     (xr_views[0].fov.angleRight - xr_views[0].fov.angleLeft) * R2D,
			     (xr_views[0].fov.angleUp - xr_views[0].fov.angleDown) * R2D);
			LOGI("eye0 pos=(%.4f,%.4f,%.4f)  eye1 pos=(%.4f,%.4f,%.4f)  IPD=%.1f mm",
			     xr_views[0].pose.position.x, xr_views[0].pose.position.y,
			     xr_views[0].pose.position.z, xr_views[1].pose.position.x,
			     xr_views[1].pose.position.y, xr_views[1].pose.position.z,
			     fabsf(xr_views[0].pose.position.x - xr_views[1].pose.position.x) * 1000.0f);
			e->logged_fov = true;
		}
		for (uint32_t eye = 0; eye < 2 && eye < located; eye++) {
			layer_views[eye].type = XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW;
			layer_views[eye].pose = xr_views[eye].pose;
			layer_views[eye].fov = xr_views[eye].fov;
			layer_views[eye].subImage.swapchain = e->eye_swapchains[eye].handle;
			layer_views[eye].subImage.imageRect.extent.width = (int32_t)e->eye_swapchains[eye].width;
			layer_views[eye].subImage.imageRect.extent.height = (int32_t)e->eye_swapchains[eye].height;
			render_view(e, eye, &layer_views[eye]);
		}
	}

	XrCompositionLayerProjection proj_layer = {0};
	proj_layer.type = XR_TYPE_COMPOSITION_LAYER_PROJECTION;
	proj_layer.space = e->local_space;
	proj_layer.viewCount = 2;
	proj_layer.views = layer_views;

	const XrCompositionLayerBaseHeader *layers[1] = {(const XrCompositionLayerBaseHeader *)&proj_layer};
	XrFrameEndInfo end_info = {0};
	end_info.type = XR_TYPE_FRAME_END_INFO;
	end_info.displayTime = frame_state.predictedDisplayTime;
	end_info.environmentBlendMode = e->blend_mode;
	end_info.layerCount = render ? 1 : 0;
	end_info.layers = render ? layers : NULL;
	XR_CHECK(xrEndFrame(e->session, &end_info), "xrEndFrame");
	return XR_SUCCESS;
}

static void
handle_session_state(Engine *e, XrSessionState new_state)
{
	switch (new_state) {
	case XR_SESSION_STATE_READY: {
		XrSessionBeginInfo sbi = {0};
		sbi.type = XR_TYPE_SESSION_BEGIN_INFO;
		sbi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
		if (XR_FAILED(xrBeginSession(e->session, &sbi)))
			LOGE("xrBeginSession failed");
		else
			e->session_running = true;
		break;
	}
	case XR_SESSION_STATE_STOPPING:
		e->session_running = false;
		xrEndSession(e->session);
		break;
	case XR_SESSION_STATE_LOSS_PENDING:
	case XR_SESSION_STATE_EXITING:
		e->session_running = false;
		break;
	default:
		break;
	}
}

static void
app_cmd(struct android_app *app, int32_t cmd)
{
	Engine *e = (Engine *)app->userData;
	switch (cmd) {
	case APP_CMD_START:
		if (!e->instance) {
			if (XR_FAILED(init_xr(e))) {
				LOGE("xr init failed — 检查:runtime APK 已装?broker 可查?设置已开悬浮窗授权");
				ANativeActivity_finish(app->activity);
			}
		}
		break;
	case APP_CMD_DESTROY:
		memset(e, 0, sizeof(*e));
		break;
	default:
		break;
	}
}

static void
poll_xr_events(Engine *e)
{
	XrEventDataBuffer event = {0};
	event.type = XR_TYPE_EVENT_DATA_BUFFER;
	while (xrPollEvent(e->instance, &event) == XR_SUCCESS) {
		switch (event.type) {
		case XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED: {
			const XrEventDataSessionStateChanged *s =
			    (const XrEventDataSessionStateChanged *)&event;
			if (s->session == e->session)
				handle_session_state(e, s->state);
			break;
		}
		case XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING:
			e->session_running = false;
			return;
		default:
			break;
		}
		event.type = XR_TYPE_EVENT_DATA_BUFFER;
		event.next = NULL;
	}
}

void
android_main(struct android_app *app)
{
	memset(&g_engine, 0, sizeof(g_engine));
	g_engine.activity = app->activity;
	app->userData = &g_engine;
	app->onAppCmd = app_cmd;

	LOGI("hello_gt start — expecting Monado runtime via Khronos broker");
	while (app->destroyRequested == 0) {
		/* XR-P2FIX14(启动卡死根因): XR 事件必须无条件轮询。
		 * XR_SESSION_STATE_READY 走 OpenXR 自己的消息管道, **不经过 ALooper**;
		 * 原实现 session_running=false 时 ALooper_pollOnce(-1) 无限阻塞,
		 * xrPollEvent 只在恰好有 Android 事件(触摸/插拔/焦点变化)时才被捎带执行
		 * —— 系统一安静, READY 事件永远没人读, app 卡死在启动态:
		 * 实测 23:37 启动 23:44 才出首帧(用户碰了手机), 00:29 的实例直接卡死。
		 * 现在: 每圈先轮询 XR 事件; 渲染态由 frame_loop 里的 xrWaitFrame 掌节奏;
		 * 等待态用 100ms 超时的 pollOnce, 保证 xrPollEvent 至少 10Hz 被调用。 */
		poll_xr_events(&g_engine);
		if (app->destroyRequested)
			break;
		if (g_engine.session_running) {
			frame_loop(&g_engine); /* P1b:含 XR_ERROR_SESSION_LOST 恢复路径 */
			continue;
		}
		int events = 0;
		struct android_poll_source *source = NULL;
		while (ALooper_pollOnce(100, NULL, &events, (void **)&source) >= 0) {
			if (source)
				source->process(app, source);
			poll_xr_events(&g_engine);
			if (app->destroyRequested)
				break;
		}
	}
}
