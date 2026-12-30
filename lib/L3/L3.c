#include <stdlib.h>
#include <math.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/minmax.h>
#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(L3);

#include "L3.h"

#if L3_SIN_METHOD == 2
#include <math.h>
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#endif

/* Privates --------------------------------------------------------------------------------------*/

#define L3_UNUSED(what) (void)(what) ///< helper macro for unused vars

#define L3_HALF_RESOLUTION_X (L3_RESOLUTION_X >> 1)
#define L3_HALF_RESOLUTION_Y (L3_RESOLUTION_Y >> 1)

/* Half of what L3_ScreenCoord holds, for the difference of two coordinates to fit too */
#define L3_SCREEN_COORD_MAX	(INT16_MAX / 2)

#define L3_PROJECTION_PLANE_HEIGHT\
	((L3_RESOLUTION_Y * L3_F * 2) / L3_RESOLUTION_X)

static L3_Vec4 normallight_vector = {0,2*L3_F/4,2*L3_F/4,L3_F};

/* Data ------------------------------------------------------------------------------------------*/

#if DT_HAS_CHOSEN(zephyr_dtcm)
#define L3_RENDER_BUFFER __GENERIC_SECTION(DTCM) __aligned(128)
#elif DT_HAS_CHOSEN(zephyr_itcm)
#define L3_RENDER_BUFFER __GENERIC_SECTION(ITCM) __aligned(128)
#else
#define L3_RENDER_BUFFER __aligned(128)
#endif

L3_RENDER_BUFFER L3_COLORTYPE L3_video_buffer[L3_RESOLUTION_X * L3_RESOLUTION_Y];

#if L3_Z_BUFFER
L3_RENDER_BUFFER L3_ZBUFTYPE L3_zBuffer[L3_MAX_PIXELS];
#endif

#if L3_Z_BUFFER == 1
	#define L3_Z_BUFFER_CMP < /* For normal z-buffer we leave out equality test to not waste
				   time by drawing over already drawn pixls. */
	#define L3_MAX_DEPTH 2147483647
	#define L3_MIN_DEPTH 0
	#define L3_zBufferFormat(depth) (depth)
#elif L3_Z_BUFFER == 2
	#define L3_Z_BUFFER_CMP <= /* For reduced z-buffer we need equality test, because
				    otherwise pixels at the maximum depth (255) would never be
				    drawn over the background (which also has the depth of 255). */
	#define L3_MAX_DEPTH 255
	#define L3_MIN_DEPTH 0
	#define L3_zBufferFormat(depth)\
		L3_min(255,(depth) >> L3_REDUCED_Z_BUFFER_GRANULARITY)
#elif L3_Z_BUFFER == 3
	#define L3_Z_BUFFER_CMP >=
	#define L3_MAX_DEPTH 0
	#define L3_MIN_DEPTH 0xFF
	#define L3_zBufferFormat(depth)\
		(L3_INVERTED_Z_TOP / L3_max(1, (depth + L3_INVERTED_Z_OFFSET) >> L3_INVERTED_Z_BOTTOM_SHIFT))
#endif

const L3_Object	*engine_global_objects[L3_MAX_OBJECTS];
L3_Index		engine_objectCount = 0;
L3_Camera		engine_camera = {0};
#ifdef CONFIG_L3_DECALS
const L3_Object		*engine_global_decals[L3_MAX_DECALS];
L3_Index		engine_decalCount = 0;

/* Decals of the frame, and its focalLength * L3_HALF_RESOLUTION_X */
static L3_DecalFrame	_L3_decalFrames[L3_MAX_DECALS];
static L3_Index		_L3_decalFrameCount;
static L3_Unit		_L3_decalProj;
#endif
#ifdef CONFIG_L3_LIGHTS
const L3_Object		*engine_global_lights[L3_MAX_LIGHTS];
L3_Index		engine_lightCount = 0;
#endif

/* the following serves to communicate info about if the triangle has been split
	and how the barycentrics should be remapped. */
uint8_t _L3_projectedTriangleState = 0; // 0 = normal, 1 = cut, 2 = split

#if L3_NEAR_CROSS_STRATEGY == 3
L3_Vec4 _L3_triangleRemapBarycentrics[6];
#endif

#if CONFIG_L3_VERTEX_CACHE_SIZE > 0
/* A vertex of the object being drawn, after the model-view transform and projection.
 * x and y are only valid if z >= L3_NEAR: the vertices in front of the near plane need
 * the clipping done by _L3_projectTriangle, which starts again from the model data.
 */
typedef struct {
	L3_Unit		z;
	L3_ScreenCoord	x;
	L3_ScreenCoord	y;
} L3_CachedVertex;

#if CONFIG_L3_VERTEX_CACHE_RELOCATION
static L3_CachedVertex L3_vertexCache[CONFIG_L3_VERTEX_CACHE_SIZE] \
	Z_GENERIC_SECTION(CONFIG_L3_VERTEX_CACHE_LOCATION);
#else
static L3_CachedVertex L3_vertexCache[CONFIG_L3_VERTEX_CACHE_SIZE];
#endif
#endif

#if CONFIG_L3_BOUNDS_CACHE_SIZE > 0
/* Bounding boxes computed at run time and kept, for the models that do not provide one
 * This is a hashlist implementation where the model address is hashed to an index.
 */
typedef struct {
	const L3_Model3D	*model;
	L3_Bounds		bounds;
} L3_BoundsCacheEntry;

BUILD_ASSERT((CONFIG_L3_BOUNDS_CACHE_SIZE & (CONFIG_L3_BOUNDS_CACHE_SIZE - 1)) == 0,
	     "CONFIG_L3_BOUNDS_CACHE_SIZE must be a power of two");

#if CONFIG_L3_BOUNDS_CACHE_RELOCATION
static L3_BoundsCacheEntry L3_boundsCache[CONFIG_L3_BOUNDS_CACHE_SIZE] \
	Z_GENERIC_SECTION(CONFIG_L3_BOUNDS_CACHE_LOCATION);
#else
static L3_BoundsCacheEntry L3_boundsCache[CONFIG_L3_BOUNDS_CACHE_SIZE];
#endif

#define L3_BOUNDS_PROBES	8
#define L3_BOUNDS_HASH(model)	((((uintptr_t)(model) >> 2U) ^ ((uintptr_t)(model) >> 9U)) & (CONFIG_L3_BOUNDS_CACHE_SIZE - 1U))

#endif

L3_Unit			engine_light_distance_min = 0.25 * L3_F;
L3_Unit			engine_light_angle_min = 0.25 * L3_F;

/* Code ------------------------------------------------------------------------------------------*/

L3_PERFORMANCE_FUNCTION
void L3_clearScreen(L3_COLORTYPE color)
{
	uint32_t index = 0;

	for (; index < L3_RESOLUTION_Y * L3_RESOLUTION_X; index++)
	{
		L3_video_buffer[index] = color;
	}
}

L3_PERFORMANCE_FUNCTION
void L3_clearScreen_with(L3_ClearPixFunc func)
{
	for (uint16_t x = 0; x < L3_RESOLUTION_X; x++) {
		for (uint16_t y = 0; y < L3_RESOLUTION_Y; y++) {
			L3_video_buffer[x + y * L3_RESOLUTION_X] = func(x, y);
		}
	}
}

L3_PERFORMANCE_FUNCTION
void L3_clear_with_skybox(L3_Skybox *skybox)
{
	L3_Mat4 transMat;
	uint8_t face;
	const L3_Texture *facet;
	L3_Vec4 p;

	L3_makeRotationMatrixZXY(-engine_camera.transform.rotation.x,
							engine_camera.transform.rotation.y,
							engine_camera.transform.rotation.z,
							transMat);

	for (uint16_t x = 0; x < L3_RESOLUTION_X; x++) {
		for (uint16_t y = 0; y < L3_RESOLUTION_Y; y++) {
			L3_Vec4 forward = {
				x - L3_HALF_RESOLUTION_X,
				y - L3_HALF_RESOLUTION_Y,
				engine_camera.focalLength * L3_HALF_RESOLUTION_X / L3_F,
				L3_F
			};
			//L3_vec3Normalize(&forward);
			L3_vec3Xmat4(&forward, transMat);
			L3_Vec4 dirabs = {
				L3_abs(forward.x),
				L3_abs(forward.y),
				L3_abs(forward.z)
			};

			if (dirabs.z >= dirabs.x && dirabs.z >= dirabs.y)
			{
				face = forward.z > 0 ? 0 : 1;
				p.x = forward.z > 0 ? forward.x : -forward.x;
				p.y = forward.y;
				p.z = dirabs.z ? dirabs.z : 1;
			} else if (dirabs.y >= dirabs.x) {
				face = forward.y > 0 ? 5 : 4;
				p.x = forward.y > 0 ? -forward.x : forward.x;
				p.y = forward.z;
				p.z = dirabs.y ? dirabs.y : 1;
			} else {
				face = forward.x > 0 ? 2 : 3;
				p.x = forward.x > 0 ? -forward.z : forward.z;
				p.y = forward.y;
				p.z = dirabs.x ? dirabs.x : 1;
			}

			facet = skybox->textures[face];

			p.x = clamp(((((p.x * facet->width - 1) / p.z) + facet->width) * 50 / 100) % facet->width, 0, facet->width);
			p.y = clamp(((((p.y * facet->height - 1) / p.z) + facet->height) * 50 / 100) % facet->height, 0, facet->height);

			L3_video_buffer[x + y * L3_RESOLUTION_X] = facet->data[p.x + p.y * facet->width];
		}
	}
}

L3_PERFORMANCE_FUNCTION
void L3_plot_line (L3_COLORTYPE color, L3_Unit x0, L3_Unit y0, L3_Unit x1, L3_Unit y1)
{
	L3_Unit dx =  abs (x1 - x0), sx = x0 < x1 ? 1 : -1;
	L3_Unit dy = -abs (y1 - y0), sy = y0 < y1 ? 1 : -1;
	L3_Unit err = dx + dy;
	L3_Unit e2; /* error value e_xy */

	for (;;){  /* loop */
		if (0 < x0 && L3_RESOLUTION_X > x0 && 0 < y0 && L3_RESOLUTION_Y > y0) {
			L3_video_buffer[x0 + y0 * L3_RESOLUTION_X] = color;
#if L3_Z_BUFFER
			L3_zBuffer[y0 * L3_RESOLUTION_X + x0] = L3_MIN_DEPTH;
#endif
		}
		if (x0 == x1 && y0 == y1) break;
		e2 = 2 * err;
		if (e2 >= dy) { err += dy; x0 += sx; } /* e_xy+e_x > 0 */
		if (e2 <= dx) { err += dx; y0 += sy; } /* e_xy+e_y < 0 */
	}
}

L3_PERFORMANCE_FUNCTION
void L3_plot_line_depth (L3_COLORTYPE color, L3_Unit x0, L3_Unit y0, L3_Unit z0,
						 L3_Unit x1, L3_Unit y1, L3_Unit z1)
{
	L3_Unit dx = abs (x1 - x0), sx = x0 < x1 ? 1 : -1;
	L3_Unit dy = abs (y1 - y0), sy = y0 < y1 ? 1 : -1;
	L3_Unit dz = abs (z1 - z0), sz = z0 < z1 ? 1 : -1;
	L3_Unit errxy = dx - dy;
	L3_Unit errxz = dx - dz;
	L3_Unit x = 0, y = 0, z = 0;
	L3_Unit rx, ry, rz;

	for (;;){  /* loop */
		if ((abs(errxy) > abs(errxz) || z >= dz) && y < dy)
		{
			if (errxy >= 0) {
				errxy -= dy;
				errxz -= dz;
				x += 1;
			}
			if (errxy <= 0) {
				errxy += dx;
				y += 1;
			}
		} else {
			if (errxz >= 0) {
				errxy -= dy;
				errxz -= dz;
				x += 1;
			}
			if (errxz <= 0) {
				errxz += dx;
				z += 1;
			}
		}
		rx = x0 + sx * x;
		ry = y0 + sy * y;
		rz = z0 + sz * z;
		if (0 < rx && L3_RESOLUTION_X > rx && 0 < ry && L3_RESOLUTION_Y > ry && L3_zTest(rx, ry, rz)) {
			L3_video_buffer[rx + ry * L3_RESOLUTION_X] = color;
#if L3_Z_BUFFER
			L3_zBuffer[ry * L3_RESOLUTION_X + rx] = L3_zBufferFormat(rz);
#endif
		}
		if (x >= dx && y >= dy && z >= dz) break;
	}
}

#if L3_Z_BUFFER

L3_PERFORMANCE_FUNCTION
inline int8_t L3_zTest(
	const L3_ScreenCoord x,
	const L3_ScreenCoord y,
	const L3_Unit depth)
{
	const uint32_t index = y * L3_RESOLUTION_X + x;
	const L3_Unit zdepth = L3_zBufferFormat(depth);

	if (zdepth L3_Z_BUFFER_CMP L3_zBuffer[index])
	{
		return 1;
	}

	return 0;
}

L3_PERFORMANCE_FUNCTION
inline int8_t L3_zTest_raw(
	const L3_ScreenCoord x,
	const L3_ScreenCoord y,
	const L3_Unit depth)
{
	const uint32_t index = y * L3_RESOLUTION_X + x;

	if (depth L3_Z_BUFFER_CMP L3_zBuffer[index])
	{
		return 1;
	}

	return 0;
}

L3_PERFORMANCE_FUNCTION
static inline int8_t L3_zTest_write(
	const L3_ScreenCoord x,
	const L3_ScreenCoord y,
	const L3_Unit depth)
{
	const uint32_t index = y * L3_RESOLUTION_X + x;
	const L3_Unit zdepth = L3_zBufferFormat(depth);

	if (zdepth L3_Z_BUFFER_CMP L3_zBuffer[index])
	{
		L3_zBuffer[index] = zdepth;
		return 1;
	}

	return 0;
}

#endif

L3_Unit L3_zBufferRead(L3_ScreenCoord x, L3_ScreenCoord y)
{
#if L3_Z_BUFFER
	return L3_zBuffer[y * L3_RESOLUTION_X + x];
#else
	L3_UNUSED(x);
	L3_UNUSED(y);

	return 0;
#endif
}

void L3_zBufferWrite(L3_ScreenCoord x, L3_ScreenCoord y, L3_Unit value)
{
#if L3_Z_BUFFER
	L3_zBuffer[y * L3_RESOLUTION_X + x] = value;
#else
	L3_UNUSED(x);
	L3_UNUSED(y);
	L3_UNUSED(value);
#endif
}

#if L3_STENCIL_BUFFER
	#define L3_STENCIL_BUFFER_SIZE\
		((L3_RESOLUTION_X * L3_RESOLUTION_Y - 1) / 8 + 1)

uint8_t L3_stencilBuffer[L3_STENCIL_BUFFER_SIZE];

static inline int8_t L3_stencilTest(
	L3_ScreenCoord x,
	L3_ScreenCoord y)
{
	uint32_t index = y * L3_RESOLUTION_X + x;
	uint32_t bit = (index & 0x00000007);
	index = index >> 3;

	uint8_t val = L3_stencilBuffer[index];

	if ((val >> bit) & 0x1)
		return 0;

	L3_stencilBuffer[index] = val | (0x1 << bit);

	return 1;
}
#endif

#define L3_COMPUTE_LERP_DEPTH\
	(L3_COMPUTE_DEPTH && (L3_PERSPECTIVE_CORRECTION == 0))

#if L3_SIN_METHOD == 0
#define L3_SIN_TABLE_LENGTH 128

static const L3_Unit L3_sinTable[L3_SIN_TABLE_LENGTH] =
{
	/* 511 was chosen here as a highest number that doesn't overflow during
		compilation for L3_F == 1024 */

	(0*L3_F)/511, (6*L3_F)/511,
	(12*L3_F)/511, (18*L3_F)/511,
	(25*L3_F)/511, (31*L3_F)/511,
	(37*L3_F)/511, (43*L3_F)/511,
	(50*L3_F)/511, (56*L3_F)/511,
	(62*L3_F)/511, (68*L3_F)/511,
	(74*L3_F)/511, (81*L3_F)/511,
	(87*L3_F)/511, (93*L3_F)/511,
	(99*L3_F)/511, (105*L3_F)/511,
	(111*L3_F)/511, (118*L3_F)/511,
	(124*L3_F)/511, (130*L3_F)/511,
	(136*L3_F)/511, (142*L3_F)/511,
	(148*L3_F)/511, (154*L3_F)/511,
	(160*L3_F)/511, (166*L3_F)/511,
	(172*L3_F)/511, (178*L3_F)/511,
	(183*L3_F)/511, (189*L3_F)/511,
	(195*L3_F)/511, (201*L3_F)/511,
	(207*L3_F)/511, (212*L3_F)/511,
	(218*L3_F)/511, (224*L3_F)/511,
	(229*L3_F)/511, (235*L3_F)/511,
	(240*L3_F)/511, (246*L3_F)/511,
	(251*L3_F)/511, (257*L3_F)/511,
	(262*L3_F)/511, (268*L3_F)/511,
	(273*L3_F)/511, (278*L3_F)/511,
	(283*L3_F)/511, (289*L3_F)/511,
	(294*L3_F)/511, (299*L3_F)/511,
	(304*L3_F)/511, (309*L3_F)/511,
	(314*L3_F)/511, (319*L3_F)/511,
	(324*L3_F)/511, (328*L3_F)/511,
	(333*L3_F)/511, (338*L3_F)/511,
	(343*L3_F)/511, (347*L3_F)/511,
	(352*L3_F)/511, (356*L3_F)/511,
	(361*L3_F)/511, (365*L3_F)/511,
	(370*L3_F)/511, (374*L3_F)/511,
	(378*L3_F)/511, (382*L3_F)/511,
	(386*L3_F)/511, (391*L3_F)/511,
	(395*L3_F)/511, (398*L3_F)/511,
	(402*L3_F)/511, (406*L3_F)/511,
	(410*L3_F)/511, (414*L3_F)/511,
	(417*L3_F)/511, (421*L3_F)/511,
	(424*L3_F)/511, (428*L3_F)/511,
	(431*L3_F)/511, (435*L3_F)/511,
	(438*L3_F)/511, (441*L3_F)/511,
	(444*L3_F)/511, (447*L3_F)/511,
	(450*L3_F)/511, (453*L3_F)/511,
	(456*L3_F)/511, (459*L3_F)/511,
	(461*L3_F)/511, (464*L3_F)/511,
	(467*L3_F)/511, (469*L3_F)/511,
	(472*L3_F)/511, (474*L3_F)/511,
	(476*L3_F)/511, (478*L3_F)/511,
	(481*L3_F)/511, (483*L3_F)/511,
	(485*L3_F)/511, (487*L3_F)/511,
	(488*L3_F)/511, (490*L3_F)/511,
	(492*L3_F)/511, (494*L3_F)/511,
	(495*L3_F)/511, (497*L3_F)/511,
	(498*L3_F)/511, (499*L3_F)/511,
	(501*L3_F)/511, (502*L3_F)/511,
	(503*L3_F)/511, (504*L3_F)/511,
	(505*L3_F)/511, (506*L3_F)/511,
	(507*L3_F)/511, (507*L3_F)/511,
	(508*L3_F)/511, (509*L3_F)/511,
	(509*L3_F)/511, (510*L3_F)/511,
	(510*L3_F)/511, (510*L3_F)/511,
	(510*L3_F)/511, (510*L3_F)/511
};

#endif

#if L3_SIN_METHOD == 2
#define L3_SIN_TABLE_LENGTH 8192
#endif

#if L3_SIN_METHOD == 3
#define L3_SIN_TABLE_LENGTH 512

static const L3_Unit L3_sinTable[L3_SIN_TABLE_LENGTH] =
{
	0.0*L3_F,
	0.012271538285719925*L3_F,
	0.024541228522912288*L3_F,
	0.03680722294135883*L3_F,
	0.049067674327418015*L3_F,
	0.06132073630220858*L3_F,
	0.07356456359966743*L3_F,
	0.0857973123444399*L3_F,
	0.0980171403295606*L3_F,
	0.11022220729388306*L3_F,
	0.1224106751992162*L3_F,
	0.13458070850712617*L3_F,
	0.14673047445536175*L3_F,
	0.15885814333386145*L3_F,
	0.17096188876030122*L3_F,
	0.18303988795514095*L3_F,
	0.19509032201612825*L3_F,
	0.20711137619221856*L3_F,
	0.2191012401568698*L3_F,
	0.2310581082806711*L3_F,
	0.24298017990326387*L3_F,
	0.25486565960451457*L3_F,
	0.26671275747489837*L3_F,
	0.27851968938505306*L3_F,
	0.29028467725446233*L3_F,
	0.3020059493192281*L3_F,
	0.3136817403988915*L3_F,
	0.3253102921622629*L3_F,
	0.33688985339222005*L3_F,
	0.34841868024943456*L3_F,
	0.3598950365349881*L3_F,
	0.37131719395183754*L3_F,
	0.3826834323650898*L3_F,
	0.3939920400610481*L3_F,
	0.40524131400498986*L3_F,
	0.41642956009763715*L3_F,
	0.4275550934302821*L3_F,
	0.43861623853852766*L3_F,
	0.44961132965460654*L3_F,
	0.46053871095824*L3_F,
	0.47139673682599764*L3_F,
	0.4821837720791227*L3_F,
	0.49289819222978404*L3_F,
	0.5035383837257176*L3_F,
	0.5141027441932217*L3_F,
	0.524589682678469*L3_F,
	0.5349976198870972*L3_F,
	0.5453249884220465*L3_F,
	0.5555702330196022*L3_F,
	0.5657318107836131*L3_F,
	0.5758081914178453*L3_F,
	0.5857978574564389*L3_F,
	0.5956993044924334*L3_F,
	0.6055110414043255*L3_F,
	0.6152315905806268*L3_F,
	0.6248594881423863*L3_F,
	0.6343932841636455*L3_F,
	0.6438315428897914*L3_F,
	0.6531728429537768*L3_F,
	0.6624157775901718*L3_F,
	0.6715589548470183*L3_F,
	0.680600997795453*L3_F,
	0.6895405447370668*L3_F,
	0.6983762494089729*L3_F,
	0.7071067811865475*L3_F,
	0.7157308252838186*L3_F,
	0.7242470829514669*L3_F,
	0.7326542716724128*L3_F,
	0.7409511253549591*L3_F,
	0.7491363945234593*L3_F,
	0.7572088465064845*L3_F,
	0.765167265622459*L3_F,
	0.773010453362737*L3_F,
	0.7807372285720944*L3_F,
	0.7883464276266062*L3_F,
	0.7958369046088835*L3_F,
	0.8032075314806448*L3_F,
	0.8104571982525948*L3_F,
	0.8175848131515837*L3_F,
	0.8245893027850253*L3_F,
	0.8314696123025452*L3_F,
	0.838224705554838*L3_F,
	0.844853565249707*L3_F,
	0.8513551931052652*L3_F,
	0.8577286100002721*L3_F,
	0.8639728561215867*L3_F,
	0.8700869911087113*L3_F,
	0.8760700941954066*L3_F,
	0.8819212643483549*L3_F,
	0.8876396204028539*L3_F,
	0.8932243011955153*L3_F,
	0.8986744656939538*L3_F,
	0.9039892931234433*L3_F,
	0.9091679830905223*L3_F,
	0.9142097557035307*L3_F,
	0.9191138516900578*L3_F,
	0.9238795325112867*L3_F,
	0.9285060804732155*L3_F,
	0.9329927988347388*L3_F,
	0.937339011912575*L3_F,
	0.9415440651830208*L3_F,
	0.9456073253805213*L3_F,
	0.9495281805930367*L3_F,
	0.9533060403541938*L3_F,
	0.9569403357322089*L3_F,
	0.9604305194155658*L3_F,
	0.9637760657954398*L3_F,
	0.9669764710448521*L3_F,
	0.970031253194544*L3_F,
	0.9729399522055601*L3_F,
	0.9757021300385286*L3_F,
	0.9783173707196277*L3_F,
	0.9807852804032304*L3_F,
	0.9831054874312163*L3_F,
	0.9852776423889412*L3_F,
	0.9873014181578584*L3_F,
	0.989176509964781*L3_F,
	0.99090263542778*L3_F,
	0.99247953459871*L3_F,
	0.9939069700023561*L3_F,
	0.9951847266721968*L3_F,
	0.996312612182778*L3_F,
	0.9972904566786902*L3_F,
	0.9981181129001492*L3_F,
	0.9987954562051724*L3_F,
	0.9993223845883495*L3_F,
	0.9996988186962042*L3_F,
	0.9999247018391445*L3_F,
	1.0*L3_F,
	0.9999247018391445*L3_F,
	0.9996988186962042*L3_F,
	0.9993223845883495*L3_F,
	0.9987954562051724*L3_F,
	0.9981181129001492*L3_F,
	0.9972904566786902*L3_F,
	0.996312612182778*L3_F,
	0.9951847266721969*L3_F,
	0.9939069700023561*L3_F,
	0.99247953459871*L3_F,
	0.99090263542778*L3_F,
	0.989176509964781*L3_F,
	0.9873014181578584*L3_F,
	0.9852776423889412*L3_F,
	0.9831054874312163*L3_F,
	0.9807852804032304*L3_F,
	0.9783173707196277*L3_F,
	0.9757021300385286*L3_F,
	0.9729399522055602*L3_F,
	0.970031253194544*L3_F,
	0.9669764710448521*L3_F,
	0.9637760657954398*L3_F,
	0.9604305194155659*L3_F,
	0.9569403357322089*L3_F,
	0.9533060403541939*L3_F,
	0.9495281805930367*L3_F,
	0.9456073253805214*L3_F,
	0.9415440651830208*L3_F,
	0.937339011912575*L3_F,
	0.9329927988347388*L3_F,
	0.9285060804732156*L3_F,
	0.9238795325112867*L3_F,
	0.9191138516900578*L3_F,
	0.9142097557035307*L3_F,
	0.9091679830905225*L3_F,
	0.9039892931234434*L3_F,
	0.8986744656939539*L3_F,
	0.8932243011955152*L3_F,
	0.8876396204028539*L3_F,
	0.881921264348355*L3_F,
	0.8760700941954066*L3_F,
	0.8700869911087115*L3_F,
	0.8639728561215868*L3_F,
	0.8577286100002721*L3_F,
	0.8513551931052652*L3_F,
	0.8448535652497072*L3_F,
	0.8382247055548382*L3_F,
	0.8314696123025455*L3_F,
	0.8245893027850252*L3_F,
	0.8175848131515837*L3_F,
	0.8104571982525948*L3_F,
	0.8032075314806449*L3_F,
	0.7958369046088836*L3_F,
	0.7883464276266063*L3_F,
	0.7807372285720946*L3_F,
	0.7730104533627371*L3_F,
	0.7651672656224591*L3_F,
	0.7572088465064847*L3_F,
	0.7491363945234593*L3_F,
	0.740951125354959*L3_F,
	0.7326542716724128*L3_F,
	0.7242470829514669*L3_F,
	0.7157308252838187*L3_F,
	0.7071067811865476*L3_F,
	0.6983762494089729*L3_F,
	0.689540544737067*L3_F,
	0.6806009977954532*L3_F,
	0.6715589548470186*L3_F,
	0.662415777590172*L3_F,
	0.6531728429537766*L3_F,
	0.6438315428897914*L3_F,
	0.6343932841636455*L3_F,
	0.6248594881423863*L3_F,
	0.6152315905806269*L3_F,
	0.6055110414043257*L3_F,
	0.5956993044924335*L3_F,
	0.585797857456439*L3_F,
	0.5758081914178454*L3_F,
	0.5657318107836135*L3_F,
	0.5555702330196022*L3_F,
	0.5453249884220464*L3_F,
	0.5349976198870972*L3_F,
	0.524589682678469*L3_F,
	0.5141027441932218*L3_F,
	0.5035383837257177*L3_F,
	0.49289819222978415*L3_F,
	0.4821837720791229*L3_F,
	0.47139673682599786*L3_F,
	0.4605387109582402*L3_F,
	0.4496113296546069*L3_F,
	0.43861623853852755*L3_F,
	0.42755509343028203*L3_F,
	0.41642956009763715*L3_F,
	0.4052413140049899*L3_F,
	0.39399204006104815*L3_F,
	0.3826834323650899*L3_F,
	0.3713171939518377*L3_F,
	0.35989503653498833*L3_F,
	0.3484186802494348*L3_F,
	0.33688985339222033*L3_F,
	0.32531029216226326*L3_F,
	0.3136817403988914*L3_F,
	0.30200594931922803*L3_F,
	0.2902846772544624*L3_F,
	0.27851968938505317*L3_F,
	0.2667127574748985*L3_F,
	0.2548656596045147*L3_F,
	0.24298017990326407*L3_F,
	0.23105810828067133*L3_F,
	0.21910124015687005*L3_F,
	0.20711137619221884*L3_F,
	0.1950903220161286*L3_F,
	0.1830398879551409*L3_F,
	0.17096188876030122*L3_F,
	0.15885814333386147*L3_F,
	0.1467304744553618*L3_F,
	0.13458070850712628*L3_F,
	0.12241067519921635*L3_F,
	0.11022220729388324*L3_F,
	0.09801714032956083*L3_F,
	0.08579731234444016*L3_F,
	0.07356456359966773*L3_F,
	0.06132073630220849*L3_F,
	0.049067674327417966*L3_F,
	0.03680722294135883*L3_F,
	0.024541228522912326*L3_F,
	0.012271538285720007*L3_F,
	1.2246467991473532e-16*L3_F,
	-0.012271538285719762*L3_F,
	-0.02454122852291208*L3_F,
	-0.03680722294135858*L3_F,
	-0.049067674327417724*L3_F,
	-0.061320736302208245*L3_F,
	-0.0735645635996675*L3_F,
	-0.08579731234443992*L3_F,
	-0.09801714032956059*L3_F,
	-0.110222207293883*L3_F,
	-0.1224106751992161*L3_F,
	-0.13458070850712606*L3_F,
	-0.14673047445536158*L3_F,
	-0.15885814333386122*L3_F,
	-0.17096188876030097*L3_F,
	-0.18303988795514065*L3_F,
	-0.19509032201612836*L3_F,
	-0.2071113761922186*L3_F,
	-0.2191012401568698*L3_F,
	-0.23105810828067108*L3_F,
	-0.24298017990326382*L3_F,
	-0.25486565960451446*L3_F,
	-0.26671275747489825*L3_F,
	-0.2785196893850529*L3_F,
	-0.2902846772544621*L3_F,
	-0.3020059493192278*L3_F,
	-0.3136817403988912*L3_F,
	-0.325310292162263*L3_F,
	-0.3368898533922201*L3_F,
	-0.34841868024943456*L3_F,
	-0.3598950365349881*L3_F,
	-0.37131719395183743*L3_F,
	-0.38268343236508967*L3_F,
	-0.39399204006104793*L3_F,
	-0.4052413140049897*L3_F,
	-0.41642956009763693*L3_F,
	-0.4275550934302818*L3_F,
	-0.4386162385385273*L3_F,
	-0.44961132965460665*L3_F,
	-0.46053871095824006*L3_F,
	-0.47139673682599764*L3_F,
	-0.48218377207912266*L3_F,
	-0.4928981922297839*L3_F,
	-0.5035383837257175*L3_F,
	-0.5141027441932216*L3_F,
	-0.5245896826784687*L3_F,
	-0.5349976198870969*L3_F,
	-0.5453249884220461*L3_F,
	-0.555570233019602*L3_F,
	-0.5657318107836132*L3_F,
	-0.5758081914178453*L3_F,
	-0.5857978574564389*L3_F,
	-0.5956993044924332*L3_F,
	-0.6055110414043254*L3_F,
	-0.6152315905806267*L3_F,
	-0.6248594881423862*L3_F,
	-0.6343932841636453*L3_F,
	-0.6438315428897913*L3_F,
	-0.6531728429537765*L3_F,
	-0.6624157775901718*L3_F,
	-0.6715589548470184*L3_F,
	-0.680600997795453*L3_F,
	-0.6895405447370668*L3_F,
	-0.6983762494089728*L3_F,
	-0.7071067811865475*L3_F,
	-0.7157308252838185*L3_F,
	-0.7242470829514668*L3_F,
	-0.7326542716724126*L3_F,
	-0.7409511253549589*L3_F,
	-0.749136394523459*L3_F,
	-0.7572088465064842*L3_F,
	-0.765167265622459*L3_F,
	-0.7730104533627367*L3_F,
	-0.7807372285720944*L3_F,
	-0.7883464276266059*L3_F,
	-0.7958369046088835*L3_F,
	-0.803207531480645*L3_F,
	-0.8104571982525947*L3_F,
	-0.8175848131515838*L3_F,
	-0.8245893027850251*L3_F,
	-0.8314696123025452*L3_F,
	-0.8382247055548379*L3_F,
	-0.844853565249707*L3_F,
	-0.8513551931052649*L3_F,
	-0.857728610000272*L3_F,
	-0.8639728561215865*L3_F,
	-0.8700869911087113*L3_F,
	-0.8760700941954067*L3_F,
	-0.8819212643483549*L3_F,
	-0.887639620402854*L3_F,
	-0.8932243011955152*L3_F,
	-0.8986744656939538*L3_F,
	-0.9039892931234431*L3_F,
	-0.9091679830905224*L3_F,
	-0.9142097557035305*L3_F,
	-0.9191138516900577*L3_F,
	-0.9238795325112865*L3_F,
	-0.9285060804732155*L3_F,
	-0.932992798834739*L3_F,
	-0.9373390119125748*L3_F,
	-0.9415440651830208*L3_F,
	-0.9456073253805212*L3_F,
	-0.9495281805930367*L3_F,
	-0.9533060403541938*L3_F,
	-0.9569403357322088*L3_F,
	-0.9604305194155657*L3_F,
	-0.9637760657954398*L3_F,
	-0.9669764710448522*L3_F,
	-0.970031253194544*L3_F,
	-0.9729399522055602*L3_F,
	-0.9757021300385285*L3_F,
	-0.9783173707196277*L3_F,
	-0.9807852804032303*L3_F,
	-0.9831054874312163*L3_F,
	-0.9852776423889411*L3_F,
	-0.9873014181578583*L3_F,
	-0.9891765099647809*L3_F,
	-0.99090263542778*L3_F,
	-0.9924795345987101*L3_F,
	-0.9939069700023561*L3_F,
	-0.9951847266721969*L3_F,
	-0.996312612182778*L3_F,
	-0.9972904566786902*L3_F,
	-0.9981181129001492*L3_F,
	-0.9987954562051724*L3_F,
	-0.9993223845883494*L3_F,
	-0.9996988186962042*L3_F,
	-0.9999247018391445*L3_F,
	-1.0*L3_F,
	-0.9999247018391445*L3_F,
	-0.9996988186962042*L3_F,
	-0.9993223845883495*L3_F,
	-0.9987954562051724*L3_F,
	-0.9981181129001492*L3_F,
	-0.9972904566786902*L3_F,
	-0.996312612182778*L3_F,
	-0.9951847266721969*L3_F,
	-0.9939069700023561*L3_F,
	-0.9924795345987101*L3_F,
	-0.99090263542778*L3_F,
	-0.9891765099647809*L3_F,
	-0.9873014181578584*L3_F,
	-0.9852776423889412*L3_F,
	-0.9831054874312164*L3_F,
	-0.9807852804032304*L3_F,
	-0.9783173707196278*L3_F,
	-0.9757021300385286*L3_F,
	-0.9729399522055603*L3_F,
	-0.970031253194544*L3_F,
	-0.9669764710448523*L3_F,
	-0.96377606579544*L3_F,
	-0.9604305194155658*L3_F,
	-0.9569403357322089*L3_F,
	-0.9533060403541939*L3_F,
	-0.9495281805930368*L3_F,
	-0.9456073253805213*L3_F,
	-0.9415440651830209*L3_F,
	-0.937339011912575*L3_F,
	-0.9329927988347391*L3_F,
	-0.9285060804732156*L3_F,
	-0.9238795325112866*L3_F,
	-0.9191138516900579*L3_F,
	-0.9142097557035306*L3_F,
	-0.9091679830905225*L3_F,
	-0.9039892931234433*L3_F,
	-0.898674465693954*L3_F,
	-0.8932243011955153*L3_F,
	-0.8876396204028542*L3_F,
	-0.881921264348355*L3_F,
	-0.8760700941954069*L3_F,
	-0.8700869911087115*L3_F,
	-0.8639728561215866*L3_F,
	-0.8577286100002722*L3_F,
	-0.8513551931052651*L3_F,
	-0.8448535652497072*L3_F,
	-0.838224705554838*L3_F,
	-0.8314696123025455*L3_F,
	-0.8245893027850253*L3_F,
	-0.817584813151584*L3_F,
	-0.8104571982525949*L3_F,
	-0.8032075314806453*L3_F,
	-0.7958369046088837*L3_F,
	-0.7883464276266061*L3_F,
	-0.7807372285720946*L3_F,
	-0.7730104533627369*L3_F,
	-0.7651672656224592*L3_F,
	-0.7572088465064846*L3_F,
	-0.7491363945234596*L3_F,
	-0.7409511253549591*L3_F,
	-0.7326542716724131*L3_F,
	-0.724247082951467*L3_F,
	-0.715730825283819*L3_F,
	-0.7071067811865477*L3_F,
	-0.6983762494089727*L3_F,
	-0.6895405447370672*L3_F,
	-0.680600997795453*L3_F,
	-0.6715589548470187*L3_F,
	-0.6624157775901718*L3_F,
	-0.6531728429537771*L3_F,
	-0.6438315428897915*L3_F,
	-0.6343932841636459*L3_F,
	-0.6248594881423865*L3_F,
	-0.6152315905806274*L3_F,
	-0.6055110414043257*L3_F,
	-0.5956993044924332*L3_F,
	-0.5857978574564391*L3_F,
	-0.5758081914178452*L3_F,
	-0.5657318107836136*L3_F,
	-0.5555702330196022*L3_F,
	-0.5453249884220468*L3_F,
	-0.5349976198870973*L3_F,
	-0.5245896826784694*L3_F,
	-0.5141027441932219*L3_F,
	-0.5035383837257181*L3_F,
	-0.49289819222978426*L3_F,
	-0.4821837720791226*L3_F,
	-0.4713967368259979*L3_F,
	-0.46053871095823995*L3_F,
	-0.449611329654607*L3_F,
	-0.43861623853852766*L3_F,
	-0.42755509343028253*L3_F,
	-0.41642956009763726*L3_F,
	-0.4052413140049904*L3_F,
	-0.39399204006104827*L3_F,
	-0.3826834323650904*L3_F,
	-0.3713171939518378*L3_F,
	-0.359895036534988*L3_F,
	-0.3484186802494349*L3_F,
	-0.33688985339222*L3_F,
	-0.32531029216226337*L3_F,
	-0.3136817403988915*L3_F,
	-0.3020059493192286*L3_F,
	-0.2902846772544625*L3_F,
	-0.27851968938505367*L3_F,
	-0.2667127574748986*L3_F,
	-0.2548656596045144*L3_F,
	-0.24298017990326418*L3_F,
	-0.231058108280671*L3_F,
	-0.21910124015687016*L3_F,
	-0.20711137619221853*L3_F,
	-0.19509032201612872*L3_F,
	-0.183039887955141*L3_F,
	-0.17096188876030177*L3_F,
	-0.15885814333386158*L3_F,
	-0.1467304744553624*L3_F,
	-0.13458070850712642*L3_F,
	-0.12241067519921603*L3_F,
	-0.11022220729388336*L3_F,
	-0.0980171403295605*L3_F,
	-0.08579731234444028*L3_F,
	-0.07356456359966741*L3_F,
	-0.06132073630220906*L3_F,
	-0.04906767432741809*L3_F,
	-0.036807222941359394*L3_F,
	-0.024541228522912448*L3_F,
	-0.012271538285720572*L3_F,

};

#endif

#if (L3_F / (L3_SIN_TABLE_LENGTH * 4)) >= 1
#define L3_SIN_TABLE_UNIT_STEP \
	(L3_F / (L3_SIN_TABLE_LENGTH * 4))
#define L3_SIN_TABLE_UNIT_MUL 1
#else
#define L3_SIN_TABLE_UNIT_STEP 1
#define L3_SIN_TABLE_UNIT_MUL \
	((L3_SIN_TABLE_LENGTH * 4) / L3_F)
#endif

void L3_mat4Copy(L3_Mat4 src, L3_Mat4 dst)
{
	for (uint8_t j = 0; j < 4; ++j)
		for (uint8_t i = 0; i < 4; ++i)
			dst[i][j] = src[i][j];
}

void L3_reflect(L3_Vec4 toLight, L3_Vec4 normal, L3_Vec4 *result)
{
	L3_Unit d = 2 * L3_vec3Dot(toLight,normal);

	result->x = (normal.x * d) / L3_F - toLight.x;
	result->y = (normal.y * d) / L3_F - toLight.y;
	result->z = (normal.z * d) / L3_F - toLight.z;
}

void L3_vec3Cross(L3_Vec4 a, L3_Vec4 b, L3_Vec4 *result)
{
	result->x = a.y * b.z - a.z * b.y;
	result->y = a.z * b.x - a.x * b.z;
	result->z = a.x * b.y - a.y * b.x;
}

void L3_triangleNormal_32(L3_Vec4 t0, L3_Vec4 t1, L3_Vec4 t2, L3_Vec4 *n)
{
	#define ANTI_OVERFLOW 32

	t1.x = (t1.x - t0.x) / ANTI_OVERFLOW;
	t1.y = (t1.y - t0.y) / ANTI_OVERFLOW;
	t1.z = (t1.z - t0.z) / ANTI_OVERFLOW;

	t2.x = (t2.x - t0.x) / ANTI_OVERFLOW;
	t2.y = (t2.y - t0.y) / ANTI_OVERFLOW;
	t2.z = (t2.z - t0.z) / ANTI_OVERFLOW;

	#undef ANTI_OVERFLOW

	L3_vec3Cross(t1,t2,n);

	L3_vec3Normalize(n);
}

void L3_triangleNormal(L3_Vec4 t0, L3_Vec4 t1, L3_Vec4 t2, L3_Vec4 *n)
{
	t1.x = (t1.x - t0.x);
	t1.y = (t1.y - t0.y);
	t1.z = (t1.z - t0.z);

	t2.x = (t2.x - t0.x);
	t2.y = (t2.y - t0.y);
	t2.z = (t2.z - t0.z);

	L3_vec3Cross(t1,t2,n);

	L3_vec3Normalize(n);
}

void L3_getIndexedTriangleValues(
	L3_Index triangleIndex,
	const L3_Index *indices,
	const L3_Unit *values,
	uint8_t numComponents,
	L3_Vec4 *v0,
	L3_Vec4 *v1,
	L3_Vec4 *v2)
{
	uint32_t i0, i1;
	L3_Unit *value;

	i0 = triangleIndex * 3;
	i1 = indices[i0] * numComponents;
	value = (L3_Unit *) v0;

	if (numComponents > 4)
		numComponents = 4;

	for (uint8_t j = 0; j < numComponents; ++j)
	{
		*value = values[i1];
		i1++;
		value++;
	}

	i0++;
	i1 = indices[i0] * numComponents;
	value = (L3_Unit *) v1;

	for (uint8_t j = 0; j < numComponents; ++j)
	{
		*value = values[i1];
		i1++;
		value++;
	}

	i0++;
	i1 = indices[i0] * numComponents;
	value = (L3_Unit *) v2;

	for (uint8_t j = 0; j < numComponents; ++j)
	{
		*value = values[i1];
		i1++;
		value++;
	}
}

L3_PERFORMANCE_FUNCTION
void L3_computeModelNormals(L3_Object *object, L3_Unit *dst,
	int8_t transformNormals)
{
	L3_Index vPos = 0;

	L3_Vec4 n;

	n.w = 0;

	L3_Vec4 ns[L3_NORMAL_COMPUTE_MAXIMUM_AVERAGE];
	L3_Index normalCount;

	for (uint32_t i = 0; i < object->model->vertexCount; ++i)
	{
		normalCount = 0;

		for (uint32_t j = 0; j < object->model->triangleCount * 3; j += 3)
		{
			if (
				(object->model->triangles[j] == i) ||
				(object->model->triangles[j + 1] == i) ||
				(object->model->triangles[j + 2] == i))
			{
				L3_Vec4 t0, t1, t2;
				uint32_t vIndex;

				#define getVertex(n)\
					vIndex = object->model->triangles[j + n] * 3;\
					t##n.x = object->model->vertices[vIndex];\
					vIndex++;\
					t##n.y = object->model->vertices[vIndex];\
					vIndex++;\
					t##n.z = object->model->vertices[vIndex];

				getVertex(0)
				getVertex(1)
				getVertex(2)

				#undef getVertex

				L3_triangleNormal_32(t0,t1,t2,&(ns[normalCount]));

				normalCount++;

				if (normalCount >= L3_NORMAL_COMPUTE_MAXIMUM_AVERAGE)
					break;
			}
		}

		n.x = L3_F;
		n.y = 0;
		n.z = 0;

		if (normalCount != 0)
		{
			// compute average

			n.x = 0;

			for (uint8_t i = 0; i < normalCount; ++i)
			{
				n.x += ns[i].x;
				n.y += ns[i].y;
				n.z += ns[i].z;
			}

			n.x /= normalCount;
			n.y /= normalCount;
			n.z /= normalCount;

			L3_vec3Normalize(&n);
		}

		dst[vPos] = n.x;
		vPos++;

		dst[vPos] = n.y;
		vPos++;

		dst[vPos] = n.z;
		vPos++;
	}

	L3_Mat4 m;

	L3_makeWorldMatrix(object->transform,m);

	if (transformNormals)
		for (L3_Index i = 0; i < object->model->vertexCount * 3; i += 3)
		{
			n.x = dst[i];
			n.y = dst[i + 1];
			n.z = dst[i + 2];

			L3_vec4Xmat4(&n,m);

			dst[i] = n.x;
			dst[i + 1] = n.y;
			dst[i + 2] = n.z;
		}
}

L3_PERFORMANCE_FUNCTION
void L3_vec4Xmat4(L3_Vec4 *v, L3_Mat4 m)
{
	L3_Vec4 vBackup;

	vBackup.x = v->x;
	vBackup.y = v->y;
	vBackup.z = v->z;
	vBackup.w = v->w;

	#define dotCol(col)\
		((vBackup.x * m[col][0]) +\
		(vBackup.y * m[col][1]) +\
		(vBackup.z * m[col][2]) +\
		(vBackup.w * m[col][3])) / L3_F

	v->x = dotCol(0);
	v->y = dotCol(1);
	v->z = dotCol(2);
	v->w = dotCol(3);
}

L3_PERFORMANCE_FUNCTION
void L3_vec3Xmat4(L3_Vec4 *v, L3_Mat4 m)
{
	L3_Vec4 vBackup;

	#undef dotCol
	#define dotCol(col)\
		(vBackup.x * m[col][0]) / L3_F +\
		(vBackup.y * m[col][1]) / L3_F +\
		(vBackup.z * m[col][2]) / L3_F +\
		m[col][3]

	vBackup.x = v->x;
	vBackup.y = v->y;
	vBackup.z = v->z;
	vBackup.w = v->w;

	v->x = dotCol(0);
	v->y = dotCol(1);
	v->z = dotCol(2);
	v->w = L3_F;
}

#undef dotCol

L3_PERFORMANCE_FUNCTION
void L3_mat4Xmat4(L3_Mat4 m1, L3_Mat4 m2)
{
	L3_Mat4 mat1;

	for (uint16_t row = 0; row < 4; ++row)
		for (uint16_t col = 0; col < 4; ++col)
			mat1[col][row] = m1[col][row];

	for (uint16_t row = 0; row < 4; ++row)
		for (uint16_t col = 0; col < 4; ++col)
		{
			m1[col][row] = 0;

			for (uint16_t i = 0; i < 4; ++i)
				m1[col][row] +=
					(mat1[i][row] * m2[col][i]) / L3_F;
		}
}

L3_PERFORMANCE_FUNCTION
L3_Unit L3_sin(L3_Unit x)
{
#if L3_SIN_METHOD == 0
	x = L3_wrap(x * L3_SIN_TABLE_UNIT_MUL / L3_SIN_TABLE_UNIT_STEP ,L3_SIN_TABLE_LENGTH * 4);
#if 0
	L3_Unit y;

	y = x % (L3_SIN_TABLE_LENGTH * 2);
	if (y == x) {
		y = x % L3_SIN_TABLE_LENGTH;
		if (y == x) {
			return L3_sinTable[y];
		} else {
			return L3_sinTable[L3_SIN_TABLE_LENGTH - y - 1];
		}
	} else {
		x = y % L3_SIN_TABLE_LENGTH;
		if (x == y) {
			return -1 * L3_sinTable[x];
		} else {
			return -1 * L3_sinTable[L3_SIN_TABLE_LENGTH - x - 1];
		}
	}
#elif 0
	int8_t positive = 1;

	if (x < L3_SIN_TABLE_LENGTH)
	{
	}
	else if (x < L3_SIN_TABLE_LENGTH * 2)
	{
		x = L3_SIN_TABLE_LENGTH * 2 - x - 1;
	}
	else if (x < L3_SIN_TABLE_LENGTH * 3)
	{
		x = x - L3_SIN_TABLE_LENGTH * 2;
		positive = 0;
	}
	else
	{
		x = L3_SIN_TABLE_LENGTH - (x - L3_SIN_TABLE_LENGTH * 3) - 1;
		positive = 0;
	}

	return positive ? L3_sinTable[x] : -1 * L3_sinTable[x];
#else
	if (x < L3_SIN_TABLE_LENGTH)
	{
		return L3_sinTable[x];
	}
	else if (x < L3_SIN_TABLE_LENGTH * 2)
	{
		return L3_sinTable[L3_SIN_TABLE_LENGTH * 2 - x - 1];
	}
	else if (x < L3_SIN_TABLE_LENGTH * 3)
	{
		return -1 * L3_sinTable[x - L3_SIN_TABLE_LENGTH * 2];
	}
	else
	{
		return -1 * L3_sinTable[L3_SIN_TABLE_LENGTH - (x - L3_SIN_TABLE_LENGTH * 3) - 1];
	}
#endif
#elif L3_SIN_METHOD == 1
	int8_t sign = 1;

	if (x < 0) // odd function
	{
		x *= -1;
		sign = -1;
	}

	x %= L3_F;

	if (x > L3_F / 2)
	{
		x -= L3_F / 2;
		sign *= -1;
	}

	L3_Unit tmp = L3_F - 2 * x;

	#define _PI2 ((L3_Unit) (9.8696044 * L3_F))
	return sign * // Bhaskara's approximation
		(((32 * x * _PI2) / L3_F) * tmp) /
		((_PI2 * (5 * L3_F - (8 * x * tmp) /
			L3_F)) / L3_F);
	#undef _PI2
#elif L3_SIN_METHOD == 2
	return sin(x * 2 * M_PI / L3_F) * L3_F;
#elif L3_SIN_METHOD == 3
	x = x * (L3_SIN_TABLE_LENGTH / L3_F);
	return L3_sinTable[((x % L3_SIN_TABLE_LENGTH) + L3_SIN_TABLE_LENGTH) % L3_SIN_TABLE_LENGTH];
#endif
}

L3_PERFORMANCE_FUNCTION
L3_Unit L3_asin(L3_Unit x)
{
#if L3_SIN_METHOD == 3
	x = x % L3_F;

	int8_t sign = 1;

	if (x < 0)
	{
		sign = -1;
	}

	int16_t low = 0, high = L3_SIN_TABLE_LENGTH -1, middle = 0;

	while (low < high) // binary search
	{
		middle = (low + high) / 2;

		L3_Unit v = L3_sinTable[middle];

		if (v > x)
			high = middle - 1;
		else if (v < x)
			low = middle + 1;
		else
			break;
	}

	return sign * middle;
#elif L3_SIN_METHOD == 0
	x = L3_clamp(x,-L3_F,L3_F);

	int8_t sign = 1;

	if (x < 0)
	{
		sign = -1;
		x *= -1;
	}

	int16_t low = 0, high = L3_SIN_TABLE_LENGTH -1, middle = 0;

	while (low <= high) // binary search
	{
		middle = (low + high) / 2;

		L3_Unit v = L3_sinTable[middle];

		if (v > x)
			high = middle - 1;
		else if (v < x)
			low = middle + 1;
		else
			break;
	}

	middle *= L3_SIN_TABLE_UNIT_STEP;

	return sign * middle;
#elif L3_SIN_METHOD == 1
	L3_Unit low = -1 * L3_F / 4,
					high = L3_F / 4,
					middle;

	while (low <= high) // binary search
	{
		middle = (low + high) / 2;

		L3_Unit v = L3_sin(middle);

		if (v > x)
			high = middle - 1;
		else if (v < x)
			low = middle + 1;
		else
			break;
	}

	return middle;
#elif L3_SIN_METHOD == 2
	return asin(x / L3_F) * 2 * M_PI * L3_F;
#endif
}

void L3_makeTranslationMat(
	L3_Unit offsetX,
	L3_Unit offsetY,
	L3_Unit offsetZ,
	L3_Mat4 m)
{
	#define M(x,y) m[x][y]
	#define S L3_F

	M(0,0) = S; M(1,0) = 0; M(2,0) = 0; M(3,0) = 0;
	M(0,1) = 0; M(1,1) = S; M(2,1) = 0; M(3,1) = 0;
	M(0,2) = 0; M(1,2) = 0; M(2,2) = S; M(3,2) = 0;
	M(0,3) = offsetX; M(1,3) = offsetY; M(2,3) = offsetZ; M(3,3) = S;

	#undef M
	#undef S
}

void L3_makeScaleMatrix(
	L3_Unit scaleX,
	L3_Unit scaleY,
	L3_Unit scaleZ,
	L3_Mat4 m)
{
	#define M(x,y) m[x][y]

	M(0,0) = scaleX; M(1,0) = 0;      M(2,0) = 0;     M(3,0) = 0;
	M(0,1) = 0;      M(1,1) = scaleY; M(2,1) = 0; M(3,1) = 0;
	M(0,2) = 0;      M(1,2) = 0;      M(2,2) = scaleZ; M(3,2) = 0;
	M(0,3) = 0;      M(1,3) = 0;     M(2,3) = 0; M(3,3) = L3_F;

	#undef M
}

L3_PERFORMANCE_FUNCTION
void L3_makeRotationMatrixZXY(
	L3_Unit byX,
	L3_Unit byY,
	L3_Unit byZ,
	L3_Mat4 m)
{
	byX *= -1;
	byY *= -1;
	byZ *= -1;

	L3_Unit sx = L3_sin(byX);
	L3_Unit sy = L3_sin(byY);
	L3_Unit sz = L3_sin(byZ);

	L3_Unit cx = L3_cos(byX);
	L3_Unit cy = L3_cos(byY);
	L3_Unit cz = L3_cos(byZ);

	#define M(x,y) m[x][y]
	#define S L3_F

	M(0,0) = (cy * cz) / S + (sy * sx * sz) / (S * S);
	M(1,0) = (cx * sz) / S;
	M(2,0) = (cy * sx * sz) / (S * S) - (cz * sy) / S;
	M(3,0) = 0;

	M(0,1) = (cz * sy * sx) / (S * S) - (cy * sz) / S;
	M(1,1) = (cx * cz) / S;
	M(2,1) = (cy * cz * sx) / (S * S) + (sy * sz) / S;
	M(3,1) = 0;

	M(0,2) = (cx * sy) / S;
	M(1,2) = -1 * sx;
	M(2,2) = (cy * cx) / S;
	M(3,2) = 0;

	M(0,3) = 0;
	M(1,3) = 0;
	M(2,3) = 0;
	M(3,3) = L3_F;

	#undef M
	#undef S
}

L3_Unit L3_sqrt(L3_Unit value)
{
	int8_t sign = 1;

	if (value < 0)
	{
		sign = -1;
		value *= -1;
	}

	uint32_t result = 0;
	uint32_t a = value;
	uint32_t b = 1u << 30;

	while (b > a)
		b >>= 2;

	while (b != 0)
	{
		if (a >= result + b)
		{
			a -= result + b;
			result = result +  2 * b;
		}

		b >>= 2;
		result >>= 1;
	}

	return result * sign;
}

L3_Unit L3_vec3Length(L3_Vec4 v)
{
	return L3_sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
}

L3_Unit L3_vec2Length(L3_Vec4 v)
{
	return L3_sqrt(v.x * v.x + v.y * v.y);
}

L3_PERFORMANCE_FUNCTION
void L3_vec3Normalize(L3_Vec4 *v)
{
	#define SCALE 16
	#define BOTTOM_LIMIT 16
	#define UPPER_LIMIT 900

	/* Here we try to decide if the vector is too small and would cause
		inaccurate result due to very its inaccurate length. If so, we scale
		it up. We can't scale up everything as big vectors overflow in length
		calculations. */

	if (
		L3_abs(v->x) <= BOTTOM_LIMIT &&
		L3_abs(v->y) <= BOTTOM_LIMIT &&
		L3_abs(v->z) <= BOTTOM_LIMIT)
	{
		v->x *= SCALE;
		v->y *= SCALE;
		v->z *= SCALE;
	}
	else if (
		L3_abs(v->x) > UPPER_LIMIT ||
		L3_abs(v->y) > UPPER_LIMIT ||
		L3_abs(v->z) > UPPER_LIMIT)
	{
		v->x /= SCALE;
		v->y /= SCALE;
		v->z /= SCALE;
	}

	#undef SCALE
	#undef BOTTOM_LIMIT
	#undef UPPER_LIMIT

	L3_Unit l = L3_vec3Length(*v);

	if (l == 0)
		return;

	v->x = (v->x * L3_F) / l;
	v->y = (v->y * L3_F) / l;
	v->z = (v->z * L3_F) / l;
}

/** Performs perspecive division (z-divide). Does NOT check for division by
	zero. */
static inline void L3_perspectiveDivide(L3_Vec4 *vector,
	L3_Unit focalLength)
{
	if (focalLength == 0)
		return;

	vector->x = (vector->x * focalLength) / vector->z;
	vector->y = (vector->y * focalLength) / vector->z;
}

static inline void L3_mapProjectionPlaneToScreen(
	L3_Vec4 point,
	L3_ScreenCoord *screenX,
	L3_ScreenCoord *screenY)
{
	/* Far to the side of the camera this does not fit in L3_ScreenCoord */
	*screenX = L3_clamp(
		L3_HALF_RESOLUTION_X +
		(point.x * L3_HALF_RESOLUTION_X) / L3_F,
		-L3_SCREEN_COORD_MAX, L3_SCREEN_COORD_MAX);

	*screenY = L3_clamp(
		L3_HALF_RESOLUTION_Y -
		(point.y * L3_HALF_RESOLUTION_X) / L3_F,
		-L3_SCREEN_COORD_MAX, L3_SCREEN_COORD_MAX);
}

L3_PERFORMANCE_FUNCTION
void L3_project3DPointToScreen(
	L3_Vec4 point,
	L3_Camera camera,
	L3_Vec4 *result)
{
	// TODO: hotfix to prevent a mapping bug probably to overlfows
	L3_Vec4 toPoint = point, camForw;

	L3_vec3Sub(&toPoint,camera.transform.translation);

	L3_vec3Normalize(&toPoint);

	L3_rotationToDirections(camera.transform.rotation,L3_FRACTIONS_PER_UNIT,
		&camForw,0,0);

	if (L3_vec3Dot(toPoint,camForw) < L3_FRACTIONS_PER_UNIT / 6)
	{
		result->z = -1;
		result->w = 0;
		return;
	}
	// end of hotfix
	L3_Mat4 m;
	L3_makeCameraMatrix(camera.transform,m);

	L3_Unit s = point.w;

	point.w = L3_F;

	L3_vec3Xmat4(&point,m);

	point.z = L3_nonZero(point.z);

	L3_perspectiveDivide(&point,camera.focalLength);

	L3_ScreenCoord x, y;

	L3_mapProjectionPlaneToScreen(point,&x,&y);

	result->x = x;
	result->y = y;
	result->z = point.z;

	result->w =
		(point.z <= 0) ? 0 :
		(
			camera.focalLength > 0 ?(
			(s * camera.focalLength * L3_RESOLUTION_X) /
				(point.z * L3_F)) :
			((camera.transform.scale.x * L3_RESOLUTION_X) / L3_F)
		);
}

void L3_lookAt(L3_Vec4 pointTo, L3_Transform3D *t)
{
	L3_Vec4 v;

	v.x = pointTo.x - t->translation.x;
	v.y = pointTo.z - t->translation.z;

	L3_Unit dx = v.x;
	L3_Unit l = L3_vec2Length(v);

	dx = (v.x * L3_F) / L3_nonZero(l); // normalize

	t->rotation.y = -1 * L3_asin(dx);

	if (v.y < 0)
		t->rotation.y = L3_F / 2 - t->rotation.y;

	v.x = pointTo.y - t->translation.y;
	v.y = l;

	l = L3_vec2Length(v);

	dx = (v.x * L3_F) / L3_nonZero(l);

	t->rotation.x = L3_asin(dx);
}

void L3_transform3DSet(
	L3_Unit tx,
	L3_Unit ty,
	L3_Unit tz,
	L3_Unit rx,
	L3_Unit ry,
	L3_Unit rz,
	L3_Unit sx,
	L3_Unit sy,
	L3_Unit sz,
	L3_Transform3D *t)
{
	t->translation.x = tx;
	t->translation.y = ty;
	t->translation.z = tz;

	t->rotation.x = rx;
	t->rotation.y = ry;
	t->rotation.z = rz;

	t->scale.x = sx;
	t->scale.y = sy;
	t->scale.z = sz;
}

void L3_cameraInit(L3_Camera *camera)
{
	camera->focalLength = L3_F;
	L3_transform3DInit(&(camera->transform));
}

void L3_rotationToDirections(
	L3_Vec4 rotation,
	L3_Unit length,
	L3_Vec4 *forw,
	L3_Vec4 *right,
	L3_Vec4 *up)
{
	L3_Mat4 m;

	L3_makeRotationMatrixZXY(rotation.x,rotation.y,rotation.z,m);

	if (forw != 0)
	{
		forw->x = 0;
		forw->y = 0;
		forw->z = length;
		L3_vec3Xmat4(forw,m);
	}

	if (right != 0)
	{
		right->x = length;
		right->y = 0;
		right->z = 0;
		L3_vec3Xmat4(right,m);
	}

	if (up != 0)
	{
		up->x = 0;
		up->y = length;
		up->z = 0;
		L3_vec3Xmat4(up,m);
	}
}

void L3_drawConfigInit(L3_DrawConfig *config)
{
	config->backfaceCulling = 2;
	config->visible = L3_VISIBLE_MODEL_TEXTURED;
}


#define L3_getFastLerpValue(state)\
	(state.valueScaled >> L3_FAST_LERP_QUALITY)

#define L3_stepFastLerp(state)\
	state.valueScaled += state.stepScaled

L3_PERFORMANCE_FUNCTION
void L3_zBufferClear(void)
{
#if L3_Z_BUFFER
	for (uint32_t i = 0; i < L3_RESOLUTION_X * L3_RESOLUTION_Y; ++i)
		L3_zBuffer[i] = L3_MAX_DEPTH;
#endif
}

L3_PERFORMANCE_FUNCTION
void L3_stencilBufferClear(void)
{
#if L3_STENCIL_BUFFER
	for (uint32_t i = 0; i < L3_STENCIL_BUFFER_SIZE; ++i)
		L3_stencilBuffer[i] = 0;
#endif
}

L3_PERFORMANCE_FUNCTION
void L3_newFrame(void)
{
	L3_zBufferClear();
	L3_stencilBufferClear();
}

#if L3_PERSPECTIVE_CORRECTION == 3
/* Depth and barycentrics of a pixel of a row, scaled for L3_FastLerpState. Takes the values
 * divided by z, which are linear on the row: at its left end (0 for b0) and their steps.
 */
static inline void L3_pcValuesAt(float recipZ, float recipZStep, float b0OverZStep,
				 float b1OverZ, float b1OverZStep, L3_Unit pixel,
				 L3_Unit *depth, L3_Unit *b0, L3_Unit *b1)
{
	/* The only division */
	const float depthScaled = (1 << L3_FAST_LERP_QUALITY) / (recipZ + recipZStep * pixel);

	*depth = depthScaled;
	*b0 = b0OverZStep * pixel * depthScaled * L3_F;
	*b1 = (b1OverZ + b1OverZStep * pixel) * depthScaled * L3_F;
}
#endif

L3_PERFORMANCE_FUNCTION
void L3_drawTriangle(L3_TriangleInfo *triangleInfos, bool subtriangle)
{
	L3_PixelInfo p = {
		.x = 0,
		.y = 0,
		.barycentric = { L3_F, 0, 0 },
		.depth = 0,
		.previousZ = 0,
		.triangle = triangleInfos,
	};

	L3_Vec4 point0;
	L3_Vec4 point1;
	L3_Vec4 point2;

	if (subtriangle) {
		point0 = triangleInfos->trianglePoints_screen.sub[0];
		point1 = triangleInfos->trianglePoints_screen.sub[1];
		point2 = triangleInfos->trianglePoints_screen.sub[2];
	} else {
		point0 = triangleInfos->trianglePoints_screen.main[0];
		point1 = triangleInfos->trianglePoints_screen.main[1];
		point2 = triangleInfos->trianglePoints_screen.main[2];
	}

	L3_Vec4 *tPointSS, *lPointSS, *rPointSS; /* points in Screen Space (in
																							L3_Units, normalized by
																							L3_F) */

	L3_Unit *barycentric0; // bar. coord that gets higher from L to R
	L3_Unit *barycentric1; // bar. coord that gets higher from R to L
	L3_Unit *barycentric2; // bar. coord that gets higher from bottom up

	// sort the vertices:

	#define assignPoints(t,a,b)\
		{\
			tPointSS = &point##t;\
			barycentric2 = &(p.barycentric[t]);\
			if (L3_triangleWinding(point##t.x,point##t.y,point##a.x,point##a.y,\
				point##b.x,point##b.y) >= 0)\
			{\
				lPointSS = &point##a; rPointSS = &point##b;\
				barycentric0 = &(p.barycentric[b]);\
				barycentric1 = &(p.barycentric[a]);\
			}\
			else\
			{\
				lPointSS = &point##b; rPointSS = &point##a;\
				barycentric0 = &(p.barycentric[a]);\
				barycentric1 = &(p.barycentric[b]);\
			}\
		}

	if (point0.y <= point1.y)
	{
		if (point0.y <= point2.y)
			assignPoints(0,1,2)
		else
			assignPoints(2,0,1)
	}
	else
	{
		if (point1.y <= point2.y)
			assignPoints(1,0,2)
		else
			assignPoints(2,0,1)
	}

	#undef assignPoints

#if L3_FLAT
	*barycentric0 = L3_F / 3;
	*barycentric1 = L3_F / 3;
	*barycentric2 = L3_F - 2 * (L3_F / 3);
#endif

	triangleInfos->triangleSize[0] = rPointSS->x - lPointSS->x;
	triangleInfos->triangleSize[1] =
		(rPointSS->y > lPointSS->y ? rPointSS->y : lPointSS->y) - tPointSS->y;

	// now draw the triangle line by line:

	L3_ScreenCoord splitY; // Y of the vertically middle point of the triangle
	L3_ScreenCoord endY;   // bottom Y of the whole triangle
	int splitOnLeft;        /* whether splitY is the y coord. of left or right
														point */

	if (rPointSS->y <= lPointSS->y)
	{
		splitY = rPointSS->y;
		splitOnLeft = 0;
		endY = lPointSS->y;
	}
	else
	{
		splitY = lPointSS->y;
		splitOnLeft = 1;
		endY = rPointSS->y;
	}

	L3_ScreenCoord currentY = tPointSS->y;

	/* We'll be using an algorithm similar to Bresenham line algorithm. The
		specifics of this algorithm are among others:

		- drawing possibly NON-CONTINUOUS line
		- NOT tracing the line exactly, but rather rasterizing one the right
			side of it, according to the pixel CENTERS, INCLUDING the pixel
			centers

		The principle is this:

		- Move vertically by pixels and accumulate the error (abs(dx/dy)).
		- If the error is greater than one (crossed the next pixel center), keep
			moving horizontally and substracting 1 from the error until it is less
			than 1 again.
		- To make this INTEGER ONLY, scale the case so that distance between
			pixels is equal to dy (instead of 1). This way the error becomes
			dx/dy * dy == dx, and we're comparing the error to (and potentially
			substracting) 1 * dy == dy. */

	int16_t
		/* triangle side:
		left     right */
		lX,      rX,       // current x position on the screen
		lDx,     rDx,      // dx (end point - start point)
		lDy,     rDy,      // dy (end point - start point)
		lInc,    rInc,     // direction in which to increment (1 or -1)
		lErr,    rErr,     // current error (Bresenham)
		lErrCmp, rErrCmp,  // helper for deciding comparison (> vs >=)
		lErrAdd, rErrAdd,  // error value to add in each Bresenham cycle
		lErrSub, rErrSub;  // error value to substract when moving in x direction

	L3_FastLerpState lSideFLS, rSideFLS;

#if L3_COMPUTE_LERP_DEPTH
	L3_FastLerpState lDepthFLS, rDepthFLS;

	#define initDepthFLS(s,p1,p2)\
		s##DepthFLS.valueScaled = p1##PointSS->z << L3_FAST_LERP_QUALITY;\
		s##DepthFLS.stepScaled = ((p2##PointSS->z << L3_FAST_LERP_QUALITY) -\
			s##DepthFLS.valueScaled) / (s##Dy != 0 ? s##Dy : 1);
#else
	#define initDepthFLS(s,p1,p2) ;
#endif

	/* init side for the algorithm, params:
		s - which side (l or r)
		p1 - point from (t, l or r)
		p2 - point to (t, l or r)
		down - whether the side coordinate goes top-down or vice versa */
	#define initSide(s,p1,p2,down)\
		s##X = p1##PointSS->x;\
		s##Dx = p2##PointSS->x - p1##PointSS->x;\
		s##Dy = p2##PointSS->y - p1##PointSS->y;\
		initDepthFLS(s,p1,p2)\
		s##SideFLS.stepScaled = (L3_F << L3_FAST_LERP_QUALITY)\
											/ (s##Dy != 0 ? s##Dy : 1);\
		s##SideFLS.valueScaled = 0;\
		if (!down)\
		{\
			s##SideFLS.valueScaled =\
				L3_F << L3_FAST_LERP_QUALITY;\
			s##SideFLS.stepScaled *= -1;\
		}\
		s##Inc = s##Dx >= 0 ? 1 : -1;\
		if (s##Dx < 0)\
			{s##Err = 0;     s##ErrCmp = 0;}\
		else\
			{s##Err = s##Dy; s##ErrCmp = 1;}\
		s##ErrAdd = L3_abs(s##Dx);\
		s##ErrSub = s##Dy != 0 ? s##Dy : 1; /* don't allow 0, could lead to an
																					infinite substracting loop */

	#define stepSide(s)\
		while (s##Err - s##Dy >= s##ErrCmp)\
		{\
			s##X += s##Inc;\
			s##Err -= s##ErrSub;\
		}\
		s##Err += s##ErrAdd;

	initSide(r,t,r,1)
	initSide(l,t,l,1)

#if L3_PERSPECTIVE_CORRECTION
	/* PC is done by linearly interpolating reciprocals from which the corrected
		velues can be computed. See
		http://www.lysator.liu.se/~mikaelk/doc/perspectivetexture/ */

	#if L3_PERSPECTIVE_CORRECTION == 1
		#define Z_RECIP_NUMERATOR\
			(L3_F * L3_F * L3_F)
	#elif L3_PERSPECTIVE_CORRECTION == 2
		#define Z_RECIP_NUMERATOR\
			(L3_F * L3_F)
	#elif L3_PERSPECTIVE_CORRECTION == 3
		#define Z_RECIP_NUMERATOR\
			1.0f
	#endif
	/* ^ This numerator is a number by which we divide values for the
		reciprocals. For PC == 2 it has to be lower because linear interpolation
		scaling would make it overflow -- this results in lower depth precision
		in bigger distance for PC == 2. */

	#if L3_PERSPECTIVE_CORRECTION == 3
	float
	#else
	L3_Unit
	#endif
		tPointRecipZ, lPointRecipZ, rPointRecipZ, /* Reciprocals of the depth of
																								each triangle point. */
		lRecip0, lRecip1, rRecip0, rRecip1;       /* Helper variables for swapping
																								the above after split. */

	tPointRecipZ = Z_RECIP_NUMERATOR / L3_nonZero(tPointSS->z);
	lPointRecipZ = Z_RECIP_NUMERATOR / L3_nonZero(lPointSS->z);
	rPointRecipZ = Z_RECIP_NUMERATOR / L3_nonZero(rPointSS->z);

	lRecip0 = tPointRecipZ;
	lRecip1 = lPointRecipZ;
	rRecip0 = tPointRecipZ;
	rRecip1 = rPointRecipZ;

	#define manageSplitPerspective(b0,b1)\
		b1##Recip0 = b0##PointRecipZ;\
		b1##Recip1 = b1##PointRecipZ;\
		b0##Recip0 = b0##PointRecipZ;\
		b0##Recip1 = tPointRecipZ;
#else
	#define manageSplitPerspective(b0,b1) ;
#endif

	// clip to the screen in y dimension:

	endY = L3_min(endY,L3_RESOLUTION_Y);

	/* Clipping above the screen (y < 0) can't be easily done here, will be
		handled inside the loop. */

	while (currentY < endY)   /* draw the triangle from top to bottom -- the
															bottom-most row is left out because, following
															from the rasterization rules (see start of the
															file), it is to never be rasterized. */
	{
		if (currentY == splitY) // reached a vertical split of the triangle?
		{
			#define manageSplit(b0,b1,s0,s1)\
				L3_Unit *tmp = barycentric##b0;\
				barycentric##b0 = barycentric##b1;\
				barycentric##b1 = tmp;\
				s0##SideFLS.valueScaled = (L3_F\
					<< L3_FAST_LERP_QUALITY) - s0##SideFLS.valueScaled;\
				s0##SideFLS.stepScaled *= -1;\
				manageSplitPerspective(s0,s1)

			if (splitOnLeft)
			{
				initSide(l,l,r,0);
				manageSplit(0,2,r,l)
			}
			else
			{
				initSide(r,r,l,0);
				manageSplit(1,2,l,r)
			}
		}

		stepSide(r)
		stepSide(l)

		if (currentY >= 0) /* clipping of pixels whose y < 0 (can't be easily done
													outside the loop because of the Bresenham-like
													algorithm steps) */
		{
			p.y = currentY;

			// draw the horizontal line

#if !L3_FLAT
			L3_Unit rowLength = L3_nonZero(rX - lX - 1); // prevent zero div

	#if L3_PERSPECTIVE_CORRECTION == 3
			const float sideScale = 1.0f / (L3_F << L3_FAST_LERP_QUALITY);
			const float lT = lSideFLS.valueScaled * sideScale;
			const float rT = rSideFLS.valueScaled * sideScale;
			const float lOverZ = lRecip1 * lT;
			const float lRecipZ = lRecip0 + (lRecip1 - lRecip0) * lT;
			const float rOverZ = rRecip1 * rT;
			const float rRecipZ = rRecip0 + (rRecip1 - rRecip0) * rT;
	#elif L3_PERSPECTIVE_CORRECTION
			L3_Unit lOverZ, lRecipZ, rOverZ, rRecipZ, lT, rT;

			lT = L3_getFastLerpValue(lSideFLS);
			rT = L3_getFastLerpValue(rSideFLS);

			lOverZ  = L3_interpolateByUnitFrom0(lRecip1,lT);
			lRecipZ = L3_interpolateByUnit(lRecip0,lRecip1,lT);

			rOverZ  = L3_interpolateByUnitFrom0(rRecip1,rT);
			rRecipZ = L3_interpolateByUnit(rRecip0,rRecip1,rT);
	#else
			L3_FastLerpState b0FLS, b1FLS;

		#if L3_COMPUTE_LERP_DEPTH
			L3_FastLerpState  depthFLS;

			depthFLS.valueScaled = lDepthFLS.valueScaled;
			depthFLS.stepScaled =
				(rDepthFLS.valueScaled - lDepthFLS.valueScaled) / rowLength;
		#endif

			b0FLS.valueScaled = 0;
			b1FLS.valueScaled = lSideFLS.valueScaled;

			b0FLS.stepScaled = rSideFLS.valueScaled / rowLength;
			b1FLS.stepScaled = -1 * lSideFLS.valueScaled / rowLength;
	#endif
#endif

			// clip to the screen in x dimension:

			L3_ScreenCoord rXClipped = L3_min(rX,L3_RESOLUTION_X),
											lXClipped = lX;

			if (lXClipped < 0)
			{
				lXClipped = 0;

#if !L3_PERSPECTIVE_CORRECTION && !L3_FLAT
				b0FLS.valueScaled -= lX * b0FLS.stepScaled;
				b1FLS.valueScaled -= lX * b1FLS.stepScaled;

	#if L3_COMPUTE_LERP_DEPTH
				depthFLS.valueScaled -= lX * depthFLS.stepScaled;
	#endif
#endif
			}

#if L3_PERSPECTIVE_CORRECTION
			L3_ScreenCoord i = lXClipped - lX;  /* helper var to save one
																							substraction in the inner
																							loop */
#endif

#if L3_PERSPECTIVE_CORRECTION >= 2
			L3_FastLerpState
				depthPC, // interpolates depth between row segments
				b0PC,    // interpolates barycentric0 between row segments
				b1PC;    // interpolates barycentric1 between row segments

			/* ^ These interpolate values between row segments (lines of pixels
					of L3_PC_APPROX_LENGTH length). After each row segment perspective
					correction is recomputed. */

	#if L3_PERSPECTIVE_CORRECTION == 3
			/* Steps for one pixel of the values divided by z, linear on the row */
			float recipZStep = 0.0f, b0OverZStep = 0.0f, b1OverZStep = 0.0f;

			/* Only when there is something to draw: z is not valid outside of the triangle */
			if (lXClipped < rXClipped)
			{
				const float rowRecip = 1.0f / rowLength;

				recipZStep = (rRecipZ - lRecipZ) * rowRecip;
				b0OverZStep = rOverZ * rowRecip;
				b1OverZStep = -lOverZ * rowRecip;
				L3_pcValuesAt(lRecipZ, recipZStep, b0OverZStep, lOverZ, b1OverZStep, i,
					&depthPC.valueScaled, &b0PC.valueScaled, &b1PC.valueScaled);
			}
	#else
			depthPC.valueScaled =
				(Z_RECIP_NUMERATOR /
				L3_nonZero(L3_interpolate(lRecipZ,rRecipZ,i,rowLength)))
				<< L3_FAST_LERP_QUALITY;

			b0PC.valueScaled =
					(
						L3_interpolateFrom0(rOverZ,i,rowLength)
						* depthPC.valueScaled
					) / (Z_RECIP_NUMERATOR / L3_F);

			b1PC.valueScaled =
					(
						(lOverZ - L3_interpolateFrom0(lOverZ,i,rowLength))
						* depthPC.valueScaled
					) / (Z_RECIP_NUMERATOR / L3_F);

	#endif

			int8_t rowCount = L3_PC_APPROX_LENGTH;
#endif

#if L3_Z_BUFFER
			uint32_t zBufferIndex = p.y * L3_RESOLUTION_X + lXClipped;
#endif

			// draw the row -- inner loop:
			for (L3_ScreenCoord x = lXClipped; x < rXClipped; ++x)
			{
				int8_t testsPassed = 1;

#if L3_STENCIL_BUFFER
				if (!L3_stencilTest(x,p.y))
					testsPassed = 0;
#endif
				p.x = x;

#if L3_COMPUTE_DEPTH
	#if L3_PERSPECTIVE_CORRECTION == 1
				p.depth = Z_RECIP_NUMERATOR /
					L3_nonZero(L3_interpolate(lRecipZ,rRecipZ,i,rowLength));
	#elif L3_PERSPECTIVE_CORRECTION >= 2
				if (rowCount >= L3_PC_APPROX_LENGTH)
				{
					// init the linear interpolation to the next PC correct value

					rowCount = 0;

		#if L3_PERSPECTIVE_CORRECTION == 3
					/* Not past the end of the row, z is not valid there */
					const L3_Unit length = L3_clamp(rowLength - i, 1, L3_PC_APPROX_LENGTH);
					const float lengthRecip = length == L3_PC_APPROX_LENGTH ?
						1.0f / L3_PC_APPROX_LENGTH : 1.0f / length;
					L3_Unit nextDepth, nextB0, nextB1;

					L3_pcValuesAt(lRecipZ, recipZStep, b0OverZStep, lOverZ, b1OverZStep, i + length,
						&nextDepth, &nextB0, &nextB1);
					depthPC.stepScaled = (nextDepth - depthPC.valueScaled) * lengthRecip;
					b0PC.stepScaled = (nextB0 - b0PC.valueScaled) * lengthRecip;
					b1PC.stepScaled = (nextB1 - b1PC.valueScaled) * lengthRecip;
		#else
					L3_Unit nextI = i + L3_PC_APPROX_LENGTH;

					if (nextI < rowLength)
					{
						L3_Unit nextDepthScaled =
							(
							Z_RECIP_NUMERATOR /
							L3_nonZero(L3_interpolate(lRecipZ,rRecipZ,nextI,rowLength))
							) << L3_FAST_LERP_QUALITY;

						depthPC.stepScaled =
							(nextDepthScaled - depthPC.valueScaled) / L3_PC_APPROX_LENGTH;

						L3_Unit nextValue =
						(
							L3_interpolateFrom0(rOverZ,nextI,rowLength)
							* nextDepthScaled
						) / (Z_RECIP_NUMERATOR / L3_F);

						b0PC.stepScaled =
							(nextValue - b0PC.valueScaled) / L3_PC_APPROX_LENGTH;

						nextValue =
						(
							(lOverZ - L3_interpolateFrom0(lOverZ,nextI,rowLength))
							* nextDepthScaled
						) / (Z_RECIP_NUMERATOR / L3_F);

						b1PC.stepScaled =
							(nextValue - b1PC.valueScaled) / L3_PC_APPROX_LENGTH;
					}
					else
					{
						/* A special case where we'd be interpolating outside the triangle.
							It seems like a valid approach at first, but it creates a bug
							in a case when the rasaterized triangle is near screen 0 and can
							actually never reach the extrapolated screen position. So we
							have to clamp to the actual end of the triangle here. */

						L3_Unit maxI = L3_nonZero(rowLength - i);

						L3_Unit nextDepthScaled =
							(
							Z_RECIP_NUMERATOR /
							L3_nonZero(rRecipZ)
							) << L3_FAST_LERP_QUALITY;

						depthPC.stepScaled =
							(nextDepthScaled - depthPC.valueScaled) / maxI;

						L3_Unit nextValue =
						(
							rOverZ
							* nextDepthScaled
						) / (Z_RECIP_NUMERATOR / L3_F);

						b0PC.stepScaled =
							(nextValue - b0PC.valueScaled) / maxI;

						b1PC.stepScaled =
							-1 * b1PC.valueScaled / maxI;
					}
		#endif
				}

				p.depth = L3_getFastLerpValue(depthPC);
	#else
				p.depth = L3_getFastLerpValue(depthFLS);
				L3_stepFastLerp(depthFLS);
	#endif
#else   // !L3_COMPUTE_DEPTH
				p.depth = (tPointSS->z + lPointSS->z + rPointSS->z) / 3;
#endif

#if L3_Z_BUFFER
				p.previousZ = L3_zBuffer[zBufferIndex];

				zBufferIndex++;

				if (!L3_zTest_write(p.x,p.y,p.depth))
					testsPassed = 0;
#endif

				if (testsPassed)
				{
#if !L3_FLAT
	#if L3_PERSPECTIVE_CORRECTION == 0
					*barycentric0 = L3_getFastLerpValue(b0FLS);
					*barycentric1 = L3_getFastLerpValue(b1FLS);
	#elif L3_PERSPECTIVE_CORRECTION == 1
					*barycentric0 =
					(
						L3_interpolateFrom0(rOverZ,i,rowLength)
						* p.depth
					) / (Z_RECIP_NUMERATOR / L3_F);

					*barycentric1 =
					(
						(lOverZ - L3_interpolateFrom0(lOverZ,i,rowLength))
						* p.depth
					) / (Z_RECIP_NUMERATOR / L3_F);
	#elif L3_PERSPECTIVE_CORRECTION >= 2
					*barycentric0 = L3_getFastLerpValue(b0PC);
					*barycentric1 = L3_getFastLerpValue(b1PC);
	#endif

					*barycentric2 =
						L3_F - *barycentric0 - *barycentric1;
#endif

#if L3_NEAR_CROSS_STRATEGY == 3
					if (_L3_projectedTriangleState != 0)
					{
						L3_Unit newBarycentric[3];

						newBarycentric[0] = L3_interpolateBarycentric(
							_L3_triangleRemapBarycentrics[0].x,
							_L3_triangleRemapBarycentrics[1].x,
							_L3_triangleRemapBarycentrics[2].x,
							p.barycentric);

						newBarycentric[1] = L3_interpolateBarycentric(
							_L3_triangleRemapBarycentrics[0].y,
							_L3_triangleRemapBarycentrics[1].y,
							_L3_triangleRemapBarycentrics[2].y,
							p.barycentric);

						/* The sum must be exact: what is missing gets multiplied by the UVs */
						newBarycentric[2] = L3_F - newBarycentric[0] - newBarycentric[1];

						p.barycentric[0] = newBarycentric[0];
						p.barycentric[1] = newBarycentric[1];
						p.barycentric[2] = newBarycentric[2];
					}
#endif
					L3_PIXEL_FUNCTION(&p);
				} // tests passed

#if !L3_FLAT
	#if L3_PERSPECTIVE_CORRECTION
					i++;
		#if L3_PERSPECTIVE_CORRECTION >= 2
					rowCount++;

					L3_stepFastLerp(depthPC);
					L3_stepFastLerp(b0PC);
					L3_stepFastLerp(b1PC);
		#endif
	#else
					L3_stepFastLerp(b0FLS);
					L3_stepFastLerp(b1FLS);
	#endif
#endif
			} // inner loop
		} // y clipping

#if !L3_FLAT
		L3_stepFastLerp(lSideFLS);
		L3_stepFastLerp(rSideFLS);

	#if L3_COMPUTE_LERP_DEPTH
		L3_stepFastLerp(lDepthFLS);
		L3_stepFastLerp(rDepthFLS);
	#endif
#endif

		++currentY;
	} // row drawing

	#undef manageSplit
	#undef initPC
	#undef initSide
	#undef stepSide
	#undef Z_RECIP_NUMERATOR
}

void L3_rotate2DPoint(L3_Unit *x, L3_Unit *y, L3_Unit angle)
{
	if (angle < L3_SIN_TABLE_UNIT_STEP)
		return; // no visible rotation

	L3_Unit angleSin = L3_sin(angle);
	L3_Unit angleCos = L3_cos(angle);

	L3_Unit xBackup = *x;

	*x =
		(angleCos * (*x)) / L3_F -
		(angleSin * (*y)) / L3_F;

	*y =
		(angleSin * xBackup) / L3_F +
		(angleCos * (*y)) / L3_F;
}

L3_PERFORMANCE_FUNCTION
void L3_makeWorldMatrix(L3_Transform3D worldTransform, L3_Mat4 m)
{
	/* This is scale x rotation x translation. Two of the three matrices are almost
	 * empty, so the two 4x4 products are written out: nine multiplies instead of 128,
	 * with the same result as going through L3_mat4Xmat4.
	 */
	L3_Mat4 r;

	L3_makeRotationMatrixZXY(
		worldTransform.rotation.x,
		worldTransform.rotation.y,
		worldTransform.rotation.z,
		r);

	for (uint8_t col = 0; col < 3; ++col)
	{
		m[col][0] = (worldTransform.scale.x * r[col][0]) / L3_F;
		m[col][1] = (worldTransform.scale.y * r[col][1]) / L3_F;
		m[col][2] = (worldTransform.scale.z * r[col][2]) / L3_F;
	}

	m[0][3] = worldTransform.translation.x;
	m[1][3] = worldTransform.translation.y;
	m[2][3] = worldTransform.translation.z;

	m[3][0] = 0;
	m[3][1] = 0;
	m[3][2] = 0;
	m[3][3] = L3_F;
}

/* Relies on the last column of a world matrix being 0, 0, 0, L3_F to leave out the terms
 * that are always zero.
 */
L3_PERFORMANCE_FUNCTION
void L3_worldMatXmat4(L3_Mat4 world, L3_Mat4 m2, L3_Mat4 dst)
{
	for (uint8_t col = 0; col < 4; ++col)
	{
		const L3_Unit c0 = m2[col][0];
		const L3_Unit c1 = m2[col][1];
		const L3_Unit c2 = m2[col][2];

		for (uint8_t row = 0; row < 3; ++row)
		{
			dst[col][row] =
				(world[0][row] * c0) / L3_F +
				(world[1][row] * c1) / L3_F +
				(world[2][row] * c2) / L3_F;
		}

		dst[col][3] =
			(world[0][3] * c0) / L3_F +
			(world[1][3] * c1) / L3_F +
			(world[2][3] * c2) / L3_F +
			m2[col][3];
	}
}

L3_PERFORMANCE_FUNCTION
void L3_makeInvertWorldMatrix(L3_Transform3D worldTransform, L3_Mat4 m)
{

	L3_makeTranslationMat(
		-worldTransform.translation.x,
		-worldTransform.translation.y,
		-worldTransform.translation.z,
		m);

	L3_Mat4 r;

	L3_makeRotationMatrixZXY(
		worldTransform.rotation.x,
		worldTransform.rotation.y,
		worldTransform.rotation.z,
		r);

	L3_mat4Transpose(r);
	L3_Mat4 s;

	L3_makeScaleMatrix(
		(L3_F * L3_F)/worldTransform.scale.x,
		(L3_F * L3_F)/worldTransform.scale.y,
		(L3_F * L3_F)/worldTransform.scale.z,
		s);

	L3_mat4Xmat4(m,r);
	L3_mat4Xmat4(m,s);
}

L3_PERFORMANCE_FUNCTION
void L3_mat4Transpose(L3_Mat4 m)
{
	L3_Unit tmp;

	for (uint8_t y = 0; y < 3; ++y)
		for (uint8_t x = 1 + y; x < 4; ++x)
		{
			tmp = m[x][y];
			m[x][y] = m[y][x];
			m[y][x] = tmp;
		}
}

void L3_makeCameraMatrix(L3_Transform3D cameraTransform, L3_Mat4 m)
{
	L3_makeTranslationMat(
		-1 * cameraTransform.translation.x,
		-1 * cameraTransform.translation.y,
		-1 * cameraTransform.translation.z,
		m);

	L3_Mat4 r;


	L3_makeRotationMatrixZXY(
		cameraTransform.rotation.x,
		cameraTransform.rotation.y,
		cameraTransform.rotation.z,
		r);

	L3_mat4Transpose(r); // transposing creates an inverse transform

	L3_Mat4 s;

	L3_makeScaleMatrix(
	cameraTransform.scale.x,
	cameraTransform.scale.y,
	cameraTransform.scale.z,s);

	L3_mat4Xmat4(m,r);
	L3_mat4Xmat4(m,s);
}

/* World-space direction to object space: inverse rotation, then inverse scale. */
static void L3_dirWorldToObject(L3_Vec4 *dir, const L3_Transform3D *t)
{
	L3_Mat4 r;

	L3_makeRotationMatrixZXY(t->rotation.x, t->rotation.y, t->rotation.z, r);
	L3_mat4Transpose(r); /* translation row stays zero */
	L3_vec3Xmat4(dir, r);

	dir->x = (dir->x * L3_F) / L3_nonZero(t->scale.x);
	dir->y = (dir->y * L3_F) / L3_nonZero(t->scale.y);
	dir->z = (dir->z * L3_F) / L3_nonZero(t->scale.z);

	L3_vec3Normalize(dir);
}

/** Checks if given triangle (in Screen Space) is at least partially visible,
	i.e. returns false if the triangle is either completely outside the frustum
	(left, right, top, bottom, near) or is invisible due to backface culling. */
L3_PERFORMANCE_FUNCTION
static inline int8_t L3_triangleIsVisible(
	L3_Vec4 p0,
	L3_Vec4 p1,
	L3_Vec4 p2,
	uint8_t backfaceCulling)
{
	#define clipTest(c,cmp,v)\
		(p0.c cmp (v) && p1.c cmp (v) && p2.c cmp (v))
	/* Prevent triangle overflow rendering errors */
	#define sizeTest(c, v)\
		(abs(p0.c - p1.c) > (v) || abs(p1.c - p2.c) > (v) || abs(p2.c - p0.c) > (v))

	if ( // outside frustum?
#if L3_NEAR_CROSS_STRATEGY == 0
			p0.z <= L3_NEAR || p1.z <= L3_NEAR || p2.z <= L3_NEAR ||
			// ^ partially in front of NEAR?
#else
			clipTest(z,<=,L3_NEAR) || // completely in front of NEAR?
#endif
			clipTest(x,<,0) ||
			clipTest(x,>=,L3_RESOLUTION_X) ||
			clipTest(y,<,0) ||
			clipTest(y,>,L3_RESOLUTION_Y)
		)
		return 0;

	#undef clipTest
	#undef sizeTest

	if (backfaceCulling != 0)
	{
		int8_t winding =
			L3_triangleWinding(p0.x,p0.y,p1.x,p1.y,p2.x,p2.y);

		if ((backfaceCulling == 1 && winding > 0) ||
				(backfaceCulling == 2 && winding < 0))
			return 0;
	}

	return 1;
}

L3_PERFORMANCE_FUNCTION
void _L3_projectVertex(const L3_Object *object, L3_Index triangleIndex,
	uint8_t vertex, L3_Mat4 projectionMatrix, L3_Vec4 *result)
{
	uint32_t vertexIndex = object->model->triangles[triangleIndex * 3 + vertex] * 3;

	result->x = object->model->vertices[vertexIndex];
	result->y = object->model->vertices[vertexIndex + 1];
	result->z = object->model->vertices[vertexIndex + 2];
	result->w = L3_F; // needed for translation

	L3_vec3Xmat4(result,projectionMatrix);

	result->w = result->z;
	/* We'll keep the non-clamped z in w for sorting. */
}

L3_PERFORMANCE_FUNCTION
void _L3_mapProjectedVertexToScreen(L3_Vec4 *vertex, L3_Unit focalLength)
{
	vertex->z = vertex->z >= L3_NEAR ? vertex->z : L3_NEAR;
	/* ^ This firstly prevents zero division in the follwoing z-divide and
		secondly "pushes" vertices that are in front of near a little bit forward,
		which makes them behave a bit better. If all three vertices end up exactly
		on NEAR, the triangle will be culled. */

	L3_perspectiveDivide(vertex,focalLength);

	L3_ScreenCoord sX, sY;

	L3_mapProjectionPlaneToScreen(*vertex,&sX,&sY);

	vertex->x = sX;
	vertex->y = sY;
}

/** Projects a triangle to the screen. If enabled, a triangle can be potentially
subdivided into two if it crosses the near plane, in which case two projected
triangles are returned (the info about splitting or cutting the triangle is
passed in global variables, see above). */
L3_PERFORMANCE_FUNCTION
void _L3_projectTriangle(
	L3_Vec4 untransformed[3],
	L3_Vec4 transformed[6],
	L3_Mat4 matrix,
	uint32_t focalLength)
{
	transformed[0] = untransformed[0];
	transformed[1] = untransformed[1];
	transformed[2] = untransformed[2];
	L3_vec3Xmat4(&transformed[0], matrix);
	L3_vec3Xmat4(&transformed[1], matrix);
	L3_vec3Xmat4(&transformed[2], matrix);
	transformed[0].w = transformed[0].z;
	transformed[1].w = transformed[1].z;
	transformed[2].w = transformed[2].z;

	_L3_projectedTriangleState = 0;

#if L3_NEAR_CROSS_STRATEGY == 2 || L3_NEAR_CROSS_STRATEGY == 3
	uint8_t infront = 0;
	uint8_t behind = 0;
	uint8_t infrontI[3];
	uint8_t behindI[3];

	for (uint8_t i = 0; i < 3; ++i)
		if (transformed[i].z < L3_NEAR)
		{
			infrontI[infront] = i;
			infront++;
		}
		else
		{
			behindI[behind] = i;
			behind++;
		}

#if L3_NEAR_CROSS_STRATEGY == 3
		for (int i = 0; i < 3; ++i)
			L3_vec4Init(&(_L3_triangleRemapBarycentrics[i]));

		_L3_triangleRemapBarycentrics[0].x = L3_F;
		_L3_triangleRemapBarycentrics[1].y = L3_F;
		_L3_triangleRemapBarycentrics[2].z = L3_F;
#endif

#define interpolateVertex \
	L3_Unit ratio =\
		((transformed[be].z - L3_NEAR) * L3_F) /\
		(transformed[be].z - transformed[in].z);\
	transformed[in].x = transformed[be].x - \
		((transformed[be].x - transformed[in].x) * ratio) /\
			L3_F;\
	transformed[in].y = transformed[be].y -\
		((transformed[be].y - transformed[in].y) * ratio) /\
			L3_F;\
	transformed[in].z = L3_NEAR;\
	if (beI != 0) {\
		beI->x = (beI->x * ratio) / L3_F;\
		beI->y = (beI->y * ratio) / L3_F;\
		ratio = L3_F - ratio;\
		beI->x += (beB->x * ratio) / L3_F;\
		beI->y += (beB->y * ratio) / L3_F;\
		beI->z = L3_F - beI->x - beI->y; }

	if (infront == 2)
	{
		// shift the two vertices forward along the edge
		for (uint8_t i = 0; i < 2; ++i)
		{
			uint8_t be = behindI[0], in = infrontI[i];

#if L3_NEAR_CROSS_STRATEGY == 3
			L3_Vec4 *beI = &(_L3_triangleRemapBarycentrics[in]),
							*beB = &(_L3_triangleRemapBarycentrics[be]);
#else
			L3_Vec4 *beI = 0, *beB = 0;
#endif

			interpolateVertex

			_L3_projectedTriangleState = 1;
		}
	}
	else if (infront == 1)
	{
		// create another triangle and do the shifts
		transformed[3] = transformed[behindI[1]];
		transformed[4] = transformed[infrontI[0]];
		transformed[5] = transformed[infrontI[0]];

#if L3_NEAR_CROSS_STRATEGY == 3
		_L3_triangleRemapBarycentrics[3] =
			_L3_triangleRemapBarycentrics[behindI[1]];
		_L3_triangleRemapBarycentrics[4] =
			_L3_triangleRemapBarycentrics[infrontI[0]];
		_L3_triangleRemapBarycentrics[5] =
			_L3_triangleRemapBarycentrics[infrontI[0]];
#endif

		for (uint8_t i = 0; i < 2; ++i)
		{
			uint8_t be = behindI[i], in = i + 4;

#if L3_NEAR_CROSS_STRATEGY == 3
			L3_Vec4 *beI = &(_L3_triangleRemapBarycentrics[in]),
							*beB = &(_L3_triangleRemapBarycentrics[be]);
#else
			L3_Vec4 *beI = 0, *beB = 0;
#endif

			interpolateVertex
		}

#if L3_NEAR_CROSS_STRATEGY == 3
		_L3_triangleRemapBarycentrics[infrontI[0]] =
			_L3_triangleRemapBarycentrics[4];
#endif

		transformed[infrontI[0]] = transformed[4];

		_L3_mapProjectedVertexToScreen(&transformed[3],focalLength);
		_L3_mapProjectedVertexToScreen(&transformed[4],focalLength);
		_L3_mapProjectedVertexToScreen(&transformed[5],focalLength);

		_L3_projectedTriangleState = 2;
	}

#undef interpolateVertex
#endif // L3_NEAR_CROSS_STRATEGY == 2

	_L3_mapProjectedVertexToScreen(&transformed[0],focalLength);
	_L3_mapProjectedVertexToScreen(&transformed[1],focalLength);
	_L3_mapProjectedVertexToScreen(&transformed[2],focalLength);
}

void L3_computeModelBounds(const L3_Model3D *model, L3_Bounds *bounds)
{
	const L3_Unit *v = model->vertices;
	L3_Unit lo[3] = {0, 0, 0};
	L3_Unit hi[3] = {0, 0, 0};

	for (L3_Index i = 0; i < model->vertexCount; i++)
	{
		for (uint8_t k = 0; k < 3U; k++)
		{
			if (i == 0 || v[k] < lo[k])
			{
				lo[k] = v[k];
			}
			if (i == 0 || v[k] > hi[k])
			{
				hi[k] = v[k];
			}
		}
		v += 3;
	}

	for (uint8_t k = 0; k < 3; k++)
	{
		bounds->center.v[k] = lo[k] + (hi[k] - lo[k]) / 2;
		bounds->half.v[k] = (hi[k] - lo[k]) / 2 + 1;
	}
}

#if CONFIG_L3_BOUNDS_CACHE_SIZE > 0

static const L3_Bounds *_L3_cachedModelBounds(const L3_Model3D *model)
{
	const uint32_t home = L3_BOUNDS_HASH(model);
	L3_BoundsCacheEntry *b = &L3_boundsCache[home];

	for (uint32_t i = 0; i < L3_BOUNDS_PROBES; i++)
	{
		L3_BoundsCacheEntry *e = &L3_boundsCache[(home + i) & (CONFIG_L3_BOUNDS_CACHE_SIZE - 1)];

		if (e->model == model)
		{
			return &e->bounds;
		}
		if (e->model == NULL)
		{
			b = e;
			break;
		}
	}

	/* Not known yet (or no room: the home entry is replaced), one pass over the vertices */
	b->model = model;
	L3_computeModelBounds(model, &b->bounds);

	return &b->bounds;
}
#endif

void L3_updateModelBounds(const L3_Model3D *model)
{
#if CONFIG_L3_BOUNDS_CACHE_SIZE > 0
	const uint32_t home = L3_BOUNDS_HASH(model);

	for (uint32_t i = 0; i < L3_BOUNDS_PROBES; i++)
	{
		L3_BoundsCacheEntry *e = &L3_boundsCache[(home + i) & (CONFIG_L3_BOUNDS_CACHE_SIZE - 1)];

		if (e->model == model)
		{
			L3_computeModelBounds(model, &e->bounds);
			return;
		}
	}

	/* Not kept (yet): it will be computed from the current vertices when asked for */
#else
	L3_UNUSED(model);
#endif
}

const L3_Bounds *L3_getModelBounds(const L3_Model3D *model)
{
	if (model->bounds != NULL)
	{
		return model->bounds;
	}

#if CONFIG_L3_BOUNDS_CACHE_SIZE > 0
	return _L3_cachedModelBounds(model);
#else
	return NULL;
#endif
}

/* The box, once transformed by the model-view matrix, is tested against the near plane
 * and the four screen edges. Every triangle of an object whose box is completely on the
 * outer side of one of them ends up culled by L3_triangleIsVisible, so the object can
 * be skipped as a whole.
 */
L3_PERFORMANCE_FUNCTION
bool L3_boundsOutOfView(const L3_Bounds *b, L3_Mat4 matrix, L3_Unit focalLength)
{
	const int64_t a = (int64_t)focalLength * L3_HALF_RESOLUTION_X;
	const int64_t bx = (int64_t)(L3_HALF_RESOLUTION_X + L3_BOUNDS_MARGIN_PIXELS) * L3_F;
	const int64_t by = (int64_t)(L3_HALF_RESOLUTION_Y + L3_BOUNDS_MARGIN_PIXELS) * L3_F;
	int64_t ext[3];
	int64_t zmax;
	L3_Vec4 center;

	/* No box, or orthographic projection, which is not handled */
	if (b == NULL || focalLength <= 0)
	{
		return false;
	}

	L3_vec4Set(&center, b->center.v[0], b->center.v[1], b->center.v[2], L3_F);
	L3_vec3Xmat4(&center, matrix);

	/* Half size of the axis-aligned box around the transformed box */
	for (uint8_t k = 0; k < 3U; k++)
	{
		ext[k] = ((int64_t)L3_abs(matrix[k][0]) * b->half.v[0] +
			  (int64_t)L3_abs(matrix[k][1]) * b->half.v[1] +
			  (int64_t)L3_abs(matrix[k][2]) * b->half.v[2]) / L3_F +
			 L3_BOUNDS_MARGIN_UNITS;
	}

	zmax = center.z + ext[2];

	/* In front of the near plane, right, left, above, below */
	return zmax < L3_NEAR ||
	       a * (center.x - ext[0]) - bx * zmax > 0 ||
	       a * (center.x + ext[0]) + bx * zmax < 0 ||
	       a * (center.y - ext[1]) - by * zmax > 0 ||
	       a * (center.y + ext[1]) + by * zmax < 0;
}

#if CONFIG_L3_VERTEX_CACHE_SIZE > 0
/* Transforms and projects all the vertices of a model once. This reads the vertex array
 * front to back, where the per-triangle path jumps around in it through the indices.
 */
static
L3_PERFORMANCE_FUNCTION
inline
void _L3_fillVertexCache(const L3_Model3D *model, L3_Mat4 matrix, L3_Unit focalLength)
{
	const L3_Index count = model->vertexCount;
	const L3_Unit *src = model->vertices;
	L3_CachedVertex *dst = L3_vertexCache;
	L3_Vec4 v;

	for (L3_Index i = 0U; i < count; i++)
	{
		v.x = src[0];
		v.y = src[1];
		v.z = src[2];
		v.w = L3_F;

		L3_vec3Xmat4(&v, matrix);

		dst->z = v.z;
		if (v.z >= L3_NEAR)
		{
			_L3_mapProjectedVertexToScreen(&v, focalLength);
			dst->x = v.x;
			dst->y = v.y;
		}

		src += 3U;
		dst++;
	}
}
#endif

#if CONFIG_L3_VERTEX_CACHE_SIZE > 0
/* L3_triangleIsVisible for three cached vertices that are all behind the near plane.
 * Same tests and same answer, but done before the triangle is written anywhere and with
 * the backface test first, as it is the one rejecting the most triangles.
 */
static
L3_PERFORMANCE_FUNCTION
inline
bool _L3_cachedTriangleIsVisible(const L3_CachedVertex *v0, const L3_CachedVertex *v1,
				 const L3_CachedVertex *v2, uint8_t backfaceCulling)
{
	const L3_Unit x0 = v0->x, x1 = v1->x, x2 = v2->x;
	const L3_Unit y0 = v0->y, y1 = v1->y, y2 = v2->y;
	const L3_Unit z0 = v0->z, z1 = v1->z, z2 = v2->z;

	if (backfaceCulling != 0)
	{
		const int8_t winding = L3_triangleWinding(x0, y0, x1, y1, x2, y2);

		if ((backfaceCulling == 1 && winding > 0) ||
		    (backfaceCulling == 2 && winding < 0))
		{
			return false;
		}
	}

	#define clipTest(c,cmp,v)\
		(c##0 cmp (v) && c##1 cmp (v) && c##2 cmp (v))
	#define sizeTest(c, v)\
		(abs(c##0 - c##1) > (v) || abs(c##1 - c##2) > (v) || abs(c##2 - c##0) > (v))

	return !(
#if L3_NEAR_CROSS_STRATEGY == 0
		z0 <= L3_NEAR || z1 <= L3_NEAR || z2 <= L3_NEAR ||
#else
		clipTest(z,<=,L3_NEAR) ||
#endif
		clipTest(x,<,0) ||
		clipTest(x,>=,L3_RESOLUTION_X) ||
		clipTest(y,<,0) ||
		clipTest(y,>,L3_RESOLUTION_Y));

	#undef clipTest
	#undef sizeTest
}
#endif

static
L3_PERFORMANCE_FUNCTION
inline
L3_Vec4 L3_getVertex(L3_TriangleInfo *triangleInfos, uint8_t index)
{
	size_t vertexIndex = triangleInfos->object->model->triangles[triangleInfos->triangleIndex * 3 + index] * 3;
	L3_Vec4 result;

	result.x = triangleInfos->object->model->vertices[vertexIndex];
	result.y = triangleInfos->object->model->vertices[vertexIndex + 1];
	result.z = triangleInfos->object->model->vertices[vertexIndex + 2];
	result.w = L3_F;
	return result;
}
static
L3_PERFORMANCE_FUNCTION
void _L3_draw_billboards(L3_Camera camera, const L3_Object *object, L3_Mat4 matCamera)
{
	L3_Mat4 matFinal, matWorld;
	L3_Vec4 transformed = { 0, 0, 0, L3_F};

	L3_makeWorldMatrix(object->transform, matWorld);
	memcpy(matFinal, matWorld, sizeof(L3_Mat4));
	L3_mat4Xmat4(matFinal,matCamera);;

	L3_vec3Xmat4(&transformed, matFinal);

	transformed.w = transformed.z;

	_L3_mapProjectedVertexToScreen(&transformed, camera.focalLength);
	if (transformed.x < 0 || transformed.x >= L3_RESOLUTION_X || transformed.y < 0 || transformed.y >= L3_RESOLUTION_Y || transformed.z <= L3_NEAR)
	{
		return;
	}

	if (object->config.visible & L3_VISIBLE_BILLBOARD_3D) {
		L3_BILLBOARD_3D_FUNCTION(transformed, object, &camera, matFinal);
	} else {
		L3_BILLBOARD_FUNCTION(transformed, object, &camera);
	}
}

#ifdef CONFIG_L3_DECALS
/* Fills _L3_decalFrames */
static void _L3_prepareDecals(const L3_Camera *camera, L3_Mat4 matCamera)
{
	const int64_t proj = (int64_t)camera->focalLength * L3_HALF_RESOLUTION_X;
	const L3_Unit near = L3_NEAR;

	_L3_decalFrameCount = 0;
	_L3_decalProj = proj;

	/* Orthographic projection is not handled */
	if (camera->focalLength <= 0) {
		return;
	}

	for (L3_Index d = 0; d < engine_decalCount; d++) {
		const L3_Object *object = engine_global_decals[d];
		const L3_Transform3D *t = &object->transform;
		const L3_Unit size[3] = {t->scale.x, t->scale.y, t->scale.z};
		/* Sphere around the box */
		const L3_Unit radius = (size[0] + size[1] + size[2]) / 2;
		L3_DecalFrame *f = &_L3_decalFrames[_L3_decalFrameCount];
		L3_Vec4 center = t->translation;
		L3_Mat4 axes;
		int64_t center_px_x, center_px_y, radius_px;
		bool ok = true;

		if (object->billboard == NULL || object->billboard->texture == NULL ||
		    size[0] <= 0 || size[1] <= 0 || size[2] <= 0) {
			continue;
		}

		/* Box center and axes in camera space, axes[k][i]: coordinate k of axis i */
		L3_vec3Xmat4(&center, matCamera);
		if (center.z + radius < near) {
			continue;
		}
		L3_makeRotationMatrixZXY(t->rotation.x, t->rotation.y, t->rotation.z, axes);
		L3_mat4Xmat4(axes, matCamera);

		for (uint8_t i = 0; i < 3; i++) {
			/* Texture V goes down, local Y up */
			const L3_Unit sign = (i == 1) ? -1 : 1;
			const int64_t center_dot_axis = (int64_t)center.x * axes[0][i] + (int64_t)center.y * axes[1][i] +
					  (int64_t)center.z * axes[2][i];
			const int64_t camera_pos = (1 << (L3_DECAL_FRACTION - 1)) - sign *
				((center_dot_axis * ((1 << L3_DECAL_FRACTION) / L3_F)) / size[i]);
			const int64_t box_scale = ((int64_t)1 << L3_DECAL_SCALE_BITS) /
						  (proj * L3_F * size[i]);

			f->ray_axis[i].x = sign * axes[0][i] * L3_F;
			f->ray_axis[i].y = -sign * axes[1][i] * L3_F;
			f->ray_axis[i].z = sign * axes[2][i] * (L3_Unit)proj;
			f->box_scale[i] = box_scale;
			f->camera_pos[i] = camera_pos;
			f->direction[i] = axes[i][2];
			/* Too far or too small */
			ok = ok && camera_pos == (int32_t)camera_pos && box_scale == (int32_t)box_scale;
		}
		if (!ok) {
			continue;
		}

		if (center.z - radius < near) {
			/* Crosses the near plane: anywhere on screen */
			f->x0 = 0;
			f->y0 = 0;
			f->x1 = L3_RESOLUTION_X - 1;
			f->y1 = L3_RESOLUTION_Y - 1;
		} else {
			/* In pixels from the screen center */
			center_px_x = (center.x * proj) / ((int64_t)center.z * L3_F);
			center_px_y = -(center.y * proj) / ((int64_t)center.z * L3_F);
			radius_px = (radius * (proj / L3_F + MAX(llabs(center_px_x),
								 llabs(center_px_y)))) /
				    (center.z - radius) + 2;
			if (center_px_x + radius_px < -L3_HALF_RESOLUTION_X ||
			    center_px_x - radius_px >= L3_HALF_RESOLUTION_X ||
			    center_px_y + radius_px < -L3_HALF_RESOLUTION_Y ||
			    center_px_y - radius_px >= L3_HALF_RESOLUTION_Y) {
				continue;
			}
			f->x0 = MAX(L3_HALF_RESOLUTION_X + center_px_x - radius_px, 0);
			f->y0 = MAX(L3_HALF_RESOLUTION_Y + center_px_y - radius_px, 0);
			f->x1 = MIN(L3_HALF_RESOLUTION_X + center_px_x + radius_px, L3_RESOLUTION_X - 1);
			f->y1 = MIN(L3_HALF_RESOLUTION_Y + center_px_y + radius_px, L3_RESOLUTION_Y - 1);
		}
		f->z0 = center.z - radius;
		f->z1 = center.z + radius;
		f->decal = object->billboard;
		_L3_decalFrameCount++;
	}
}

/* Sets the decals of a projected triangle: the ones it may be in the box of and faces */
static inline void _L3_triangleDecals(L3_TriangleInfo *triangleInfos)
{
	const L3_Vec4 *p = triangleInfos->trianglePoints_screen.all;
	const L3_Index points = (_L3_projectedTriangleState == 2) ? 6 : 3;
	L3_Unit tri_min[3] = {p[0].x, p[0].y, p[0].z};
	L3_Unit tri_max[3] = {p[0].x, p[0].y, p[0].z};
	int64_t x1, y1, x2, y2, area;
	int64_t inv_z0, inv_z1, inv_z2, inv_z_dx, inv_z_dy, inv_z_base, normal_x, normal_y, facing_limit;
	L3_Index count = 0;

	for (L3_Index point = 1; point < points; point++) {
		tri_min[0] = L3_min(tri_min[0], p[point].x);
		tri_max[0] = L3_max(tri_max[0], p[point].x);
		tri_min[1] = L3_min(tri_min[1], p[point].y);
		tri_max[1] = L3_max(tri_max[1], p[point].y);
		tri_min[2] = L3_min(tri_min[2], p[point].z);
		tri_max[2] = L3_max(tri_max[2], p[point].z);
	}

	for (L3_Index i = 0; i < _L3_decalFrameCount && count < L3_MAX_TRIANGLE_DECALS; i++) {
		const L3_DecalFrame *f = &_L3_decalFrames[i];

		if (tri_max[0] >= f->x0 && tri_min[0] <= f->x1 && tri_max[1] >= f->y0 && tri_min[1] <= f->y1 &&
		    tri_max[2] >= f->z0 && tri_min[2] <= f->z1) {
			triangleInfos->decals[count] = f;
			count++;
		}
	}
	if (count == 0 || tri_min[2] <= 0) {
		return;
	}

	x1 = p[1].x - p[0].x;
	y1 = p[1].y - p[0].y;
	x2 = p[2].x - p[0].x;
	y2 = p[2].y - p[0].y;
	area = x1 * y2 - x2 * y1;
	if (area == 0) {
		return;
	}

	/* 1 / z is linear on screen: plane through the corners */
	inv_z0 = (1 << L3_DECAL_INV_Z_BITS) / p[0].z;
	inv_z1 = (1 << L3_DECAL_INV_Z_BITS) / p[1].z - inv_z0;
	inv_z2 = (1 << L3_DECAL_INV_Z_BITS) / p[2].z - inv_z0;
	inv_z_dx = ((inv_z1 * y2 - inv_z2 * y1) * (1 << L3_DECAL_INV_Z_FRACTION)) / area;
	inv_z_dy = ((inv_z2 * x1 - inv_z1 * x2) * (1 << L3_DECAL_INV_Z_FRACTION)) / area;
	if (inv_z_dx != (int32_t)inv_z_dx || inv_z_dy != (int32_t)inv_z_dy) {
		/* Edge-on */
		return;
	}
	inv_z_base = inv_z0 * (1 << L3_DECAL_INV_Z_FRACTION) -
		     inv_z_dx * (p[0].x - L3_HALF_RESOLUTION_X) -
		     inv_z_dy * (p[0].y - L3_HALF_RESOLUTION_Y);
	triangleInfos->decal_inv_depth[0] = inv_z_dx;
	triangleInfos->decal_inv_depth[1] = inv_z_dy;
	triangleInfos->decal_inv_depth[2] = inv_z_base;

	/* The plane gives the triangle normal, away from the camera: (normal_x, normal_y,
	 * inv_z_base). Its length is taken as the sum of the three.
	 */
	normal_x = (inv_z_dx * _L3_decalProj) / L3_F;
	normal_y = -(inv_z_dy * _L3_decalProj) / L3_F;
	facing_limit = (llabs(normal_x) + llabs(normal_y) + llabs(inv_z_base)) *
		       L3_DECAL_FACING_MIN;
	for (L3_Index i = 0; i < count; i++) {
		const L3_DecalFrame *f = triangleInfos->decals[i];

		if (normal_x * f->direction[0] + normal_y * f->direction[1] +
		    inv_z_base * f->direction[2] > facing_limit) {
			triangleInfos->decals[triangleInfos->decal_cnt] = f;
			triangleInfos->decal_cnt++;
		}
	}
}
#endif

/* returns triangles drawn */
__attribute__((flatten))
L3_PERFORMANCE_FUNCTION
uint32_t L3_draw(L3_Camera camera, const L3_Object **objects, L3_Index objectCount)
{
	uint32_t drawnTriangles = 0;
	L3_Mat4 matFinal, matWorld, matCamera;
	L3_TriangleInfo	triangleInfos;
	L3_Vec4 transformed_normal_light;
	int draw;
#if CONFIG_L3_VERTEX_CACHE_SIZE > 0
	bool cached;
	bool fromCache;
#endif
	bool visible;

	L3_Index objectIndex;

	/* Camera matrix */
	L3_makeCameraMatrix(camera.transform,matCamera);
#ifdef CONFIG_L3_DECALS
	_L3_prepareDecals(&camera, matCamera);
#endif

	for (objectIndex = 0; objectIndex < objectCount; ++objectIndex)
	{
		triangleInfos.object = objects[objectIndex];

		/* Dont render if no visible tags */
		if (!triangleInfos.object->config.visible)
			continue;

		/* Billboard rendering */
		if(triangleInfos.object->config.visible & L3_VISIBLE_BILLBOARD)
		{
			_L3_draw_billboards(camera, triangleInfos.object, matCamera);
			continue;
		}

		/* Pre render, per-model hook */
		L3_MODEL_FUNCTION(triangleInfos.object);

		/* Object to World Matrix */
		L3_makeWorldMatrix(triangleInfos.object->transform, matWorld);
		/* View Matrix */
		L3_worldMatXmat4(matWorld, matCamera, matFinal);

		/* Compute single-vector direction in object space */
		if (triangleInfos.object->config.visible & L3_VISIBLE_LIGHTED) {
			L3_makeInvertWorldMatrix(triangleInfos.object->transform, triangleInfos.matWorldToObject);
			memcpy(triangleInfos.matWorld, matWorld, sizeof(L3_Mat4));
		}
		if(triangleInfos.object->config.visible & L3_VISIBLE_NORMALLIGHT) {
			transformed_normal_light = normallight_vector;
			L3_dirWorldToObject(&transformed_normal_light, &triangleInfos.object->transform);
		}

		L3_Index triangleCount = triangleInfos.object->model->triangleCount;

#if CONFIG_L3_VERTEX_CACHE_SIZE > 0
		cached = triangleInfos.object->model->vertexCount <= CONFIG_L3_VERTEX_CACHE_SIZE;
		if (cached)
		{
			_L3_fillVertexCache(triangleInfos.object->model, matFinal, camera.focalLength);
		}
#endif

		for (triangleInfos.triangleIndex = 0; triangleInfos.triangleIndex < triangleCount;
		     triangleInfos.triangleIndex++)
		{
#if CONFIG_L3_VERTEX_CACHE_SIZE > 0
			fromCache = false;
			if (cached)
			{
				const L3_Index *indices =
					&triangleInfos.object->model->triangles[triangleInfos.triangleIndex * 3];
				const L3_CachedVertex *v0 = &L3_vertexCache[indices[0]];
				const L3_CachedVertex *v1 = &L3_vertexCache[indices[1]];
				const L3_CachedVertex *v2 = &L3_vertexCache[indices[2]];
				const uint8_t infront = (v0->z < L3_NEAR) + (v1->z < L3_NEAR) + (v2->z < L3_NEAR);

				if (infront == 3)
				{
					/* Completely in front of the near plane: culled */
					continue;
				}
				if (infront == 0)
				{
					/* Common case, no clipping: all there is to do is already cached,
					 * and most triangles are rejected without being written out.
					 */
					if (!_L3_cachedTriangleIsVisible(v0, v1, v2,
							triangleInfos.object->config.backfaceCulling))
					{
						continue;
					}
					L3_vec4Set(&triangleInfos.trianglePoints_screen.main[0], v0->x, v0->y, v0->z, v0->z);
					L3_vec4Set(&triangleInfos.trianglePoints_screen.main[1], v1->x, v1->y, v1->z, v1->z);
					L3_vec4Set(&triangleInfos.trianglePoints_screen.main[2], v2->x, v2->y, v2->z, v2->z);
					_L3_projectedTriangleState = 0;
					fromCache = true;
				}
			}
			visible = fromCache;
			if (!fromCache)
#endif
			{
				/* Get object-space triangle vertices */
				triangleInfos.trianglePoints_object[0] = L3_getVertex(&triangleInfos, 0);
				triangleInfos.trianglePoints_object[1] = L3_getVertex(&triangleInfos, 1);
				triangleInfos.trianglePoints_object[2] = L3_getVertex(&triangleInfos, 2);
				/* View + Projection applied to triangle vertices */
				_L3_projectTriangle(triangleInfos.trianglePoints_object, triangleInfos.trianglePoints_screen.all, matFinal, camera.focalLength);

				visible = L3_triangleIsVisible(triangleInfos.trianglePoints_screen.main[0],
					triangleInfos.trianglePoints_screen.main[1],
					triangleInfos.trianglePoints_screen.main[2],
					triangleInfos.object->config.backfaceCulling);
			}

			if (visible)
			{
#ifdef CONFIG_L3_DECALS
				triangleInfos.decal_cnt = 0;
				if (_L3_decalFrameCount > 0 &&
				    (triangleInfos.object->config.visible & L3_VISIBLE_DECALS)) {
					_L3_triangleDecals(&triangleInfos);
				}
#endif
				/* Fetch object-space triangle normals if available, and only for the
				 * shading modes that use them: it is a flash read per drawn triangle.
				 */
				if ((triangleInfos.object->config.visible &
				     (L3_VISIBLE_NORMALLIGHT | L3_VISIBLE_NORMALDIFF | L3_VISIBLE_LIGHTED)) &&
				    triangleInfos.object->model->triangleNormals != 0) {
					triangleInfos.triangleNormal.x = triangleInfos.object->model->triangleNormals[triangleInfos.triangleIndex*3+0];
					triangleInfos.triangleNormal.y = triangleInfos.object->model->triangleNormals[triangleInfos.triangleIndex*3+1];
					triangleInfos.triangleNormal.z = triangleInfos.object->model->triangleNormals[triangleInfos.triangleIndex*3+2];
					triangleInfos.triangleNormal.w = L3_F;
				}

#if defined(L3_TRIANGLE_FUNCTION_WORLD_EN) && L3_TRIANGLE_FUNCTION_WORLD_EN
				/* World matrix applied to triangle vertices */
				_L3_projectVertex(triangleInfos.object, triangleInfos.triangleIndex, 0, matWorld, &(triangleInfos.trianglePoints_world[0]));
				_L3_projectVertex(triangleInfos.object, triangleInfos.triangleIndex, 1, matWorld, &(triangleInfos.trianglePoints_world[1]));
				_L3_projectVertex(triangleInfos.object, triangleInfos.triangleIndex, 2, matWorld, &(triangleInfos.trianglePoints_world[2]));

				/* per-Triangle hook with world vertexes */
				draw = L3_TRIANGLE_FUNCTION_WORLD(&triangleInfos, transformed_normal_light);
#else
				draw = 1;
#endif
				#ifdef CONFIG_L3_LIGHTS
				triangleInfos.light_cnt = 0;
				/* Calculate light vectors dot product in object space, relative to triangle position */
				if((triangleInfos.object->config.visible & L3_VISIBLE_LIGHTED) && triangleInfos.object->model->triangleNormals != 0) {
#if CONFIG_L3_VERTEX_CACHE_SIZE > 0
					if (fromCache)
					{
						/* Not fetched yet */
						triangleInfos.trianglePoints_object[0] = L3_getVertex(&triangleInfos, 0);
						triangleInfos.trianglePoints_object[1] = L3_getVertex(&triangleInfos, 1);
						triangleInfos.trianglePoints_object[2] = L3_getVertex(&triangleInfos, 2);
					}
#endif
					/* Triangle middle vertex */
					triangleInfos.triangleMiddle_object.x = (triangleInfos.trianglePoints_object[0].x + triangleInfos.trianglePoints_object[1].x + triangleInfos.trianglePoints_object[2].x) / 3;
					triangleInfos.triangleMiddle_object.y = (triangleInfos.trianglePoints_object[0].y + triangleInfos.trianglePoints_object[1].y + triangleInfos.trianglePoints_object[2].y) / 3;
					triangleInfos.triangleMiddle_object.z = (triangleInfos.trianglePoints_object[0].z + triangleInfos.trianglePoints_object[1].z + triangleInfos.trianglePoints_object[2].z) / 3;
					triangleInfos.triangleMiddle_object.w = L3_F;

					for (L3_Index lightIndex = 0; lightIndex < engine_lightCount; lightIndex++) {
						L3_Pixel_Light *light = &triangleInfos.lights[triangleInfos.light_cnt];
						const L3_Vec4 scale = triangleInfos.object->transform.scale;
						const L3_Unit size = (engine_global_lights[lightIndex]->transform.scale.y * 3) / 2;
						uint8_t good = 3;

						light->light = engine_global_lights[lightIndex];

						L3_Vec4 light_pos = light->light->transform.translation;

						L3_vec3Xmat4(&light_pos, triangleInfos.matWorldToObject);

						/* For triangle middle only */
						if (triangleInfos.object->config.visible & L3_VISIBLE_LIGHTED_TRIANGLE) {
							light->pos[0] = light_pos;
							light->dist[0] = L3_distanceManhattanScaled(light_pos, triangleInfos.triangleMiddle_object, scale);
							if (light->dist[0] > size) {
								continue;
							}

							light->dir[0].x = light_pos.x - triangleInfos.triangleMiddle_object.x;
							light->dir[0].y = light_pos.y - triangleInfos.triangleMiddle_object.y;
							light->dir[0].z = light_pos.z - triangleInfos.triangleMiddle_object.z;
							L3_vec3NormalizeFast(&light->dir[0]);
							light->dot[0] = L3_vec3Dot(triangleInfos.triangleNormal, light->dir[0]);
						}
						/* For all 3 corners */
						if (triangleInfos.object->config.visible & L3_VISIBLE_LIGHTED_PIXEL) {
							for (uint8_t i = 1; i < 4; i++) {
								const L3_Vec4 corner = triangleInfos.trianglePoints_object[i - 1];
								light->pos[i] = light_pos;
								light->dist[i] = L3_distanceManhattanScaled(light_pos, corner, scale);

								if (light->dist[i] > size) {
									good--;
								}

								light->dir[i].x = light_pos.x - corner.x;
								light->dir[i].y = light_pos.y - corner.y;
								light->dir[i].z = light_pos.z - corner.z;
								L3_vec3NormalizeFast(&light->dir[i]);
								light->dot[i] = L3_vec3Dot(triangleInfos.triangleNormal, light->dir[i]);
							}
						}
						if (good > 0) {
							triangleInfos.light_cnt++;
						}
					}
				}
				#endif

				if (draw) {
					/* per-Triangle hook without world vertexes */
					draw = L3_TRIANGLE_FUNCTION_SCREEN(&triangleInfos, transformed_normal_light);
				}
				if (draw)
				{
					L3_drawTriangle(&triangleInfos, false);
					drawnTriangles += 1;

					if (_L3_projectedTriangleState == 2) // draw potential subtriangle
					{
#if L3_NEAR_CROSS_STRATEGY == 3
						_L3_triangleRemapBarycentrics[0] = _L3_triangleRemapBarycentrics[3];
						_L3_triangleRemapBarycentrics[1] = _L3_triangleRemapBarycentrics[4];
						_L3_triangleRemapBarycentrics[2] = _L3_triangleRemapBarycentrics[5];
#endif

						L3_drawTriangle(&triangleInfos, true);
						drawnTriangles += 1;
					}
				}
			}
		}
	}
	return drawnTriangles;
}


/* Zephyr Code -----------------------------------------------------------------------------------*/

static uint16_t L3_zephyr_putpixel_current_render_mode = 0;
static L3_Unit	triangleNormalDot = L3_F;
static L3_Unit	triangleLightMul[4];
static L3_Unit	triangleLightDistance[4];
static L3_COLORTYPE triangleLightColor[4];
bool has_light = false;

#ifdef CONFIG_L3_DECALS
/* Draws the decals of the triangle over the color of a pixel. Kept out of the pixel function
 * for the pixels that have none.
 */
static __attribute__((noinline)) L3_PERFORMANCE_FUNCTION
L3_COLORTYPE _L3_decalPixel(const L3_PixelInfo *p, L3_COLORTYPE color)
{
	const L3_TriangleInfo *tri = p->triangle;

	for (L3_Index slot = 0; slot < tri->decal_cnt; slot++) {
		const L3_DecalFrame *f = tri->decals[slot];
		const L3_Texture *tex = f->decal->texture;
		const L3_Unit dx = p->x - L3_HALF_RESOLUTION_X;
		const L3_Unit dy = p->y - L3_HALF_RESOLUTION_Y;
		int64_t box_pos[3];
		uint32_t inv_depth, shifted_depth, texel;
		uint8_t axis;

		if (p->x < f->x0 || p->x > f->x1 || p->y < f->y0 || p->y > f->y1) {
			continue;
		}

		inv_depth = (tri->decal_inv_depth[0] * (uint32_t)dx +
			     tri->decal_inv_depth[1] * (uint32_t)dy + tri->decal_inv_depth[2]) >>
			    L3_DECAL_INV_Z_FRACTION;
		if (inv_depth == 0 || inv_depth > (1U << (L3_DECAL_INV_Z_BITS - 4))) {
			continue;
		}

		shifted_depth = UINT32_MAX / inv_depth;
		for (axis = 0; axis < 3; axis++) {
			const L3_Unit ray_dot_axis = f->ray_axis[axis].x * dx +
						     f->ray_axis[axis].y * dy + f->ray_axis[axis].z;

			box_pos[axis] = (((((int64_t)shifted_depth * ray_dot_axis) >> L3_DECAL_SHIFT) *
					  f->box_scale[axis]) >> L3_DECAL_SHIFT) + f->camera_pos[axis];
			/* Outside the box */
			if (((uint64_t)box_pos[axis] >> L3_DECAL_FRACTION) != 0) {
				break;
			}
		}
		if (axis < 3) {
			continue;
		}

		texel = tex->data[(((uint32_t)box_pos[0] * tex->width) >> L3_DECAL_FRACTION) +
				  (((uint32_t)box_pos[1] * tex->height) >> L3_DECAL_FRACTION) *
				  tex->width];
		if (texel > f->decal->transparency.transparency_threshold) {
			color = (color * (0xFF - f->decal->transparency.transparency) +
				 texel * f->decal->transparency.transparency) / 0xFF;
		}
	}

	return color;
}
#endif

L3_PERFORMANCE_FUNCTION
inline void zephyr_putpixel(L3_PixelInfo *p)
{
	float depthmul = 1.0;
	L3_COLORTYPE color = p->triangle->color;
	L3_COLORTYPE restore_color;

	if (unlikely(0 > p->x && L3_RESOLUTION_X <= p->x && 0 > p->y && L3_RESOLUTION_Y <= p->y)) return;

	if (L3_zephyr_putpixel_current_render_mode & L3_VISIBLE_MODEL_TEXTURED) {
		const L3_Texture *tex = p->triangle->texture;
		const uint8_t shift = p->triangle->textureShift;
		const L3_Unit *uvs = p->triangle->uvs;
		const L3_Unit u = abs(L3_interpolateBarycentric(uvs[0], uvs[2], uvs[4],
								p->barycentric)) % tex->width;
		const L3_Unit v = abs(L3_interpolateBarycentric(uvs[1], uvs[3], uvs[5],
								p->barycentric)) % tex->height;
		const L3_Unit texel = p->triangle->textureData[(u >> shift) +
							       (v >> shift) * (tex->width >> shift)];

		/* Same for the whole triangle, only the fading ones need the blend */
		if (p->triangle->textureWeight == 1 << L3_TEXTURE_WEIGHT_SHIFT) {
			color = texel;
		} else {
			color += ((texel - color) * p->triangle->textureWeight) >>
				 L3_TEXTURE_WEIGHT_SHIFT;
		}
	}
#ifdef CONFIG_L3_DECALS
	/* Decals, before the lights to be lit too */
	if (unlikely(p->triangle->decal_cnt > 0)) {
		color = _L3_decalPixel(p, color);
	}
#endif
	/* Only modify color if under light threshold */
	if (L3_zephyr_putpixel_current_render_mode & L3_VISIBLE_THRESLIGHT ? color <= L3_COLORTYPE_LIGHT_THRES : true) {
		if (L3_zephyr_putpixel_current_render_mode & L3_VISIBLE_DISTANCELIGHT) {
			//depthmul = (p->depth * p->depth) / 524288;
			depthmul = sqrt(p->depth) / 64;
			depthmul = 1 / (depthmul != 0 ? depthmul : 1);
			depthmul = depthmul > 1 ? 1 : depthmul;
			color *= depthmul;
		}
		if (L3_zephyr_putpixel_current_render_mode & L3_VISIBLE_NORMALLIGHT)
		{
			color = (4*color)/6 + clamp(((L3_Unit)color * triangleNormalDot) / L3_F, (-3*color)/8, (2*color)/6);
		} else if (L3_zephyr_putpixel_current_render_mode & L3_VISIBLE_NORMALDIFF)
		{
			color = (4*color)/6 + ((L3_Unit)((2*color)/6) * triangleNormalDot) / L3_F;
		}
		if (p->triangle->object->config.visible & L3_VISIBLE_LIGHTED) {
			if (has_light && p->depth <= L3_FAR_DEPTH) {
				L3_Unit x;
				L3_Unit y;
				L3_COLORTYPE c;
				if (p->triangle->object->config.visible & L3_VISIBLE_LIGHTED_PIXEL) {
					x = L3_interpolateBarycentric(triangleLightDistance[1], triangleLightDistance[2], triangleLightDistance[3], p->barycentric);
					y = L3_interpolateBarycentric(triangleLightMul[1], triangleLightMul[2], triangleLightMul[3], p->barycentric);
					c = L3_interpolateBarycentric(triangleLightColor[1], triangleLightColor[2], triangleLightColor[3], p->barycentric);
				} else {
					x = triangleLightDistance[0];
					y = triangleLightMul[0];
					c = triangleLightColor[0];
				}
				x = max(1, L3_F - x);
				if (y > 0 && x > y) {
					y = x;
				}
				restore_color = color;
				color = min(0xff, (((color * x * max(engine_light_angle_min, y)) / (0x100 * L3_F)) * c) / 0x100);
				if (color < (restore_color * engine_light_angle_min) / L3_F) {
					color = (restore_color * engine_light_angle_min) / L3_F;
				}
			} else {
				color = (color * engine_light_angle_min) / L3_F;
			}
		}
	}
	L3_video_buffer[p->x + p->y * L3_RESOLUTION_X] = color;
}

#if defined(L3_TRIANGLE_FUNCTION_WORLD_EN) && L3_TRIANGLE_FUNCTION_WORLD_EN
L3_PERFORMANCE_FUNCTION
int zephyr_drawtriangle_world(L3_TriangleInfo *triangleInfos, L3_Vec4 normalLightDir)
{
	L3_zephyr_putpixel_current_render_mode = triangleInfos->object->config.visible;

	if (triangleInfos->object->model->triangleNormals == 0) {
		L3_triangleNormal(triangleInfos->trianglePoints_world[0], triangleInfos->trianglePoints_world[1], triangleInfos->trianglePoints_world[2], &triangleInfos->triangleNormal);
	}

	if (L3_zephyr_putpixel_current_render_mode & L3_VISIBLE_NORMALLIGHT) {
		triangleNormalDot = L3_vec3Dot(triangleInfos->triangleNormal, normalLightDir);
	} else if (L3_zephyr_putpixel_current_render_mode & L3_VISIBLE_NORMALDIFF) {
		triangleNormalDot = (triangleInfos->triangleNormal.x + triangleInfos->triangleNormal.y + triangleInfos->triangleNormal.z) / 3;
	}

	return 1;
}

#endif

L3_PERFORMANCE_FUNCTION
int zephyr_drawtriangle_screen(L3_TriangleInfo *triangleInfos, L3_Vec4 normalLightDir)
{
#if !defined(L3_TRIANGLE_FUNCTION_WORLD_EN) || !L3_TRIANGLE_FUNCTION_WORLD_EN
	L3_zephyr_putpixel_current_render_mode = triangleInfos->object->config.visible;

	if (triangleInfos->object->model->triangleNormals != 0) {
		if (L3_zephyr_putpixel_current_render_mode & L3_VISIBLE_NORMALLIGHT) {
			triangleNormalDot = L3_vec3Dot(triangleInfos->triangleNormal, normalLightDir);
		} else if (L3_zephyr_putpixel_current_render_mode & L3_VISIBLE_NORMALDIFF) {
			triangleNormalDot = (triangleInfos->triangleNormal.x + triangleInfos->triangleNormal.y + triangleInfos->triangleNormal.z) / 3;
		}
	} else {
		L3_zephyr_putpixel_current_render_mode &= ~(L3_VISIBLE_NORMALLIGHT | L3_VISIBLE_NORMALDIFF | L3_VISIBLE_LIGHTED);
	}
#endif

#define point0 triangleInfos->trianglePoints_screen.main[0]
#define point1 triangleInfos->trianglePoints_screen.main[1]
#define point2 triangleInfos->trianglePoints_screen.main[2]

	if (L3_zephyr_putpixel_current_render_mode & L3_VISIBLE_MODEL_WIREFRAME_ANY) {
		point0.x = clamp(point0.x, -L3_TRI_OVRFL_WIREFRAME, L3_TRI_OVRFL_WIREFRAME);
		point1.x = clamp(point1.x, -L3_TRI_OVRFL_WIREFRAME, L3_TRI_OVRFL_WIREFRAME);
		point2.x = clamp(point2.x, -L3_TRI_OVRFL_WIREFRAME, L3_TRI_OVRFL_WIREFRAME);
		point0.y = clamp(point0.y, -L3_TRI_OVRFL_WIREFRAME, L3_TRI_OVRFL_WIREFRAME);
		point1.y = clamp(point1.y, -L3_TRI_OVRFL_WIREFRAME, L3_TRI_OVRFL_WIREFRAME);
		point2.y = clamp(point2.y, -L3_TRI_OVRFL_WIREFRAME, L3_TRI_OVRFL_WIREFRAME);
		point0.z = clamp(point0.z, -L3_TRI_OVRFL_WIREFRAME, L3_TRI_OVRFL_WIREFRAME);
		point1.z = clamp(point1.z, -L3_TRI_OVRFL_WIREFRAME, L3_TRI_OVRFL_WIREFRAME);
		point2.z = clamp(point2.z, -L3_TRI_OVRFL_WIREFRAME, L3_TRI_OVRFL_WIREFRAME);
		L3_COLORTYPE color = triangleInfos->object->solid_color;
		color = MIN(255, color + L3_VISIBLE_MODEL_WIREFRAME_COLOR);
		if (L3_zephyr_putpixel_current_render_mode & L3_VISIBLE_MODEL_WIREFRAME_DEPTH) {
			L3_plot_line_depth(color, point0.x, point0.y, point0.z, point1.x, point1.y, point1.z);
			L3_plot_line_depth(color, point2.x, point2.y, point2.z, point1.x, point1.y, point1.z);
			L3_plot_line_depth(color, point2.x, point2.y, point2.z, point0.x, point0.y, point0.z);
		} else if (L3_zephyr_putpixel_current_render_mode & L3_VISIBLE_MODEL_WIREFRAME) {
			color = MIN(255, color + L3_VISIBLE_MODEL_WIREFRAME_COLOR);
			L3_plot_line(color, point0.x, point0.y, point1.x, point1.y);
			L3_plot_line(color, point2.x, point2.y, point1.x, point1.y);
			L3_plot_line(color, point2.x, point2.y, point0.x, point0.y);
		}
		if (!(L3_zephyr_putpixel_current_render_mode & ~L3_VISIBLE_MODEL_WIREFRAME_ANY))
			return 0;
	}

#undef point0
#undef point1
#undef point2

	triangleInfos->texture = NULL;
	triangleInfos->color = triangleInfos->object->solid_color;
	if (L3_zephyr_putpixel_current_render_mode & L3_VISIBLE_MODEL_TEXTURED) {
		const L3_Model3D *model = triangleInfos->object->model;
		const L3_Texture *tex = model->triangleTextures[
			model->triangleTextureIndex[triangleInfos->triangleIndex]];
		const L3_Unit *uvs = &model->triangleUVs[triangleInfos->triangleIndex * 6];
		const L3_Vec4 *pts = triangleInfos->trianglePoints_screen.all;
		const uint8_t cnt = (_L3_projectedTriangleState == 2) ? 6 : 3;
		L3_Unit depth = pts[0].z;

		/* The nearest point decides for the whole triangle */
		for (uint8_t point = 1; point < cnt; point++) {
			depth = L3_min(depth, pts[point].z);
		}

		triangleInfos->texture = tex;
		triangleInfos->uvs = uvs;
		if (tex == NULL) {
			L3_zephyr_putpixel_current_render_mode &= ~L3_VISIBLE_MODEL_TEXTURED;
		} else if (depth > L3_FAR_DEPTH) {
			/* Flat: the pixels do not read the texture */
			L3_zephyr_putpixel_current_render_mode &= ~L3_VISIBLE_MODEL_TEXTURED;
			triangleInfos->color = tex->far_data != NULL ? tex->far_color :
				tex->data[abs(uvs[0]) % tex->width +
					  (abs(uvs[1]) % tex->height) * tex->width];
		} else {
			triangleInfos->textureData = tex->data;
			triangleInfos->textureShift = 0;
			triangleInfos->textureWeight = 1 << L3_TEXTURE_WEIGHT_SHIFT;
			if (tex->far_data != NULL && depth > L3_FAR_TEXTURE_DEPTH) {
				triangleInfos->textureData = tex->far_data;
				triangleInfos->textureShift = tex->far_shift;
				triangleInfos->color = tex->far_color;
				if (depth > L3_FAR_FADE_DEPTH) {
					triangleInfos->textureWeight =
						((L3_FAR_DEPTH - depth) << L3_TEXTURE_WEIGHT_SHIFT) /
						(L3_FAR_DEPTH - L3_FAR_FADE_DEPTH);
				}
			}
		}
	}

	#ifdef CONFIG_L3_LIGHTS
	has_light = false;

	if ((triangleInfos->object->config.visible & L3_VISIBLE_LIGHTED) && triangleInfos->light_cnt > 0) {
		L3_Unit lastpower[4] = {-0x3FFFFFFF, -0x3FFFFFFF, -0x3FFFFFFF, -0x3FFFFFFF};
		L3_Unit d;
		for (L3_Index i = 0; i < triangleInfos->light_cnt; i++) {
			L3_Unit size = triangleInfos->lights[i].light->transform.scale.x;
			L3_Unit falloff = triangleInfos->lights[i].light->transform.scale.y;
			uint8_t l = 1;
			uint8_t j = 1;
			if (triangleInfos->object->config.visible & L3_VISIBLE_LIGHTED_TRIANGLE) {
				j = 0;
			}
			if (triangleInfos->object->config.visible & L3_VISIBLE_LIGHTED_PIXEL) {
				l = 4;
			}
			for (; j < l; j++) {
				d = triangleInfos->lights[i].dist[j];
				d = d * (d / L3_nonZero(falloff / L3_F));
				L3_Unit x = max(1, (L3_F - d / size));
				L3_Unit y = triangleInfos->lights[i].dot[j];
				if (y > 0 && x > y) {
					y = x;
				}
				L3_Unit power = x * y * triangleInfos->lights[i].light->solid_color;
				if (power > lastpower[j]) {
					triangleLightDistance[j] = d / size;
					triangleLightMul[j] = triangleInfos->lights[i].dot[j];
					triangleLightColor[j] = triangleInfos->lights[i].light->solid_color;
					lastpower[j] = power;
				}
			}
		}
		has_light = true;
	}
	#endif

	return 1;
}

// L3_PERFORMANCE_FUNCTION
// inline int zephyr_drawtriangle(L3_Vec4 point0, L3_Vec4 point1, L3_Vec4 point2,
// 								L3_Index objectIndex, L3_Index triangleIndex)
// {
// 	L3_COLORTYPE color = engine_global_objects[objectIndex]->solid_color;
// 	color = MIN(255, color + 16);
// 	//LOG_ERR("x:%d, y:%d, z:%d", point0.x, point0.y, point0.z);
// 	L3_plot_line(color, point0.x, point0.y, point1.x, point1.y);
// 	L3_plot_line(color, point2.x, point2.y, point1.x, point1.y);
// 	L3_plot_line(color, point2.x, point2.y, point0.x, point0.y);
// 	return 0;
// }

static L3_PERFORMANCE_FUNCTION
void zephyr_drawbillboard_draw(const L3_Vec4 point, const L3_Transform3D *transform, L3_Unit z,
							   const L3_Unit scale, const L3_Texture *texture, const L3_Transparency *transparency,
							   const L3_Unit focal, const bool zslow, const bool frontify)
{
	const float scale_x = ((float)(transform->scale.x * focal) / (float)point.z) * ((float)scale/0x4000) * L3_RESOLUTION_X / L3_F;
	const float scale_y = ((float)(transform->scale.y * focal) / (float)point.z) * ((float)scale/0x4000) * L3_RESOLUTION_X / L3_F;
	const int scaled_width = texture->width * scale_x;
	const int scaled_height = texture->height * scale_y;

	const int startx = point.x - scaled_width / 2;
	const int endx =  MIN(point.x + scaled_width / 2, L3_RESOLUTION_X);
	const int starty = point.y - scaled_height / 2;
	const int endy =  MIN(point.y + scaled_height / 2, L3_RESOLUTION_Y);

	for (int i = MAX(0, startx); i < endx; i++) {
		const int m = (float)(i - startx) / scale_x;
		for (int j = MAX(0, starty); j < endy; j++) {
			if (frontify) {
				//z = point.z + abs(i - point.x) - abs(j - point.y) * 3;
				z = point.z * 5 / 10;
				z = L3_zBufferFormat(z < 0 ? 0 : z);
			}
			if (zslow ? !L3_zTest_raw(i, j, z) : false)
				continue;
			const int n = (float)(j - starty) / scale_y;
			if (texture->data[m + n * texture->width] > transparency->transparency_threshold && transparency->transparency > 0) {
				//L3_video_buffer[j * L3_RESOLUTION_X + i] = texture->data[m + n * texture->width];
				L3_video_buffer[j * L3_RESOLUTION_X + i] = (L3_video_buffer[j * L3_RESOLUTION_X + i] * (0xFF - transparency->transparency) +  texture->data[m + n * texture->width] * transparency->transparency) / 0xFF;
				#if L3_Z_BUFFER
				L3_zBuffer[j * L3_RESOLUTION_X + i] = z;
				#endif
			}
		}
	}
}


L3_PERFORMANCE_FUNCTION
int zephyr_drawbillboard_3D(const L3_Vec4 point, const L3_Object *billboard, const L3_Camera *camera,
							L3_Mat4 matFinal)
{
	const L3_Unit z_center = L3_zBufferFormat(point.z);
	if (!L3_zTest_raw(point.x, point.y, z_center))
		return 0;

	const bool zslow = billboard->config.visible & L3_VISIBLE_BILLBOARD_ZSLOW;
	const bool frontify = billboard->config.visible & L3_VISIBLE_BILLBOARD_FRONTIFY;
	const int focal = camera->focalLength != 0 ? camera->focalLength : 1;
	const L3_Unit y_off = L3_F / billboard->billboard_3D->y_cnt;
	const L3_Unit xz_off = L3_F / billboard->billboard_3D->xz_cnt;
	L3_Vec4 forward = { 362, 0, 362, L3_F };
	L3_Vec4 up = { 0, L3_F, 0, L3_F };
	L3_Vec4 center = { 0, 0, 0, L3_F };

	L3_vec3Xmat4(&forward, matFinal);
	L3_vec3Xmat4(&up, matFinal);
	L3_vec3Xmat4(&center, matFinal);

	forward.x = forward.x - center.x;
	forward.y = forward.y - center.y;
	forward.z = forward.z - center.z;
	up.x = up.x - center.x;
	up.y = up.y - center.y;
	up.z = up.z - center.z;

	int ycnt = forward.x <= 0 ? forward.z / 4 + 128 : 512 - (forward.z / 4 + 128);
	int xzcnt = -(up.x + up.z <= 0 ? up.y / 4 + 128 : 512 - (up.y / 4 + 128)) + 280;
	xzcnt = xzcnt < 0 ? abs(xzcnt) * 2 + xz_off: xzcnt * 2;

	size_t index_xz = ((xzcnt / xz_off) % billboard->billboard_3D->xz_cnt) * billboard->billboard_3D->y_cnt;
	size_t index = (ycnt / y_off + 1) % billboard->billboard_3D->y_cnt
			+ index_xz;
	if (index < billboard->billboard_3D->texture_cnt) {
		zephyr_drawbillboard_draw(point, &billboard->transform, z_center,
							billboard->billboard_3D->scale, billboard->billboard_3D->textures[index],
							&billboard->billboard_3D->transparency,
							focal, zslow, frontify);
	}

	return 0;
}

L3_PERFORMANCE_FUNCTION
int zephyr_drawbillboard(const L3_Vec4 point, const L3_Object *billboard, const L3_Camera *camera)
{
	const L3_Unit z_center = L3_zBufferFormat(point.z);
	if (!L3_zTest_raw(point.x, point.y, z_center))
		return 0;

	const bool zslow = billboard->config.visible & L3_VISIBLE_BILLBOARD_ZSLOW;
	const bool frontify = billboard->config.visible & L3_VISIBLE_BILLBOARD_FRONTIFY;
	const int focal = camera->focalLength != 0 ? camera->focalLength : 1;

	zephyr_drawbillboard_draw(point, &billboard->transform, z_center,
							  billboard->billboard->scale, billboard->billboard->texture,
							  &billboard->billboard->transparency,
							  focal, zslow, frontify);

	return 0;
}

L3_PERFORMANCE_FUNCTION
int zephyr_model(const L3_Object *object)
{
	return 0;
}

void L3_normallight_vector(const L3_Vec4 vec)
{
	normallight_vector = vec;
}
