// JPOV 后端几何桥接 —— 公开几何类型（jpov::*）↔ 仓库 geom 类型 的显式转换
//
// 只允许出现在**后端**（src/），绝不放进公开头文件。公开接口用 jpov::Vec/Quaternion/
// Mat4（见 interface/geom.h）；后端在想用仓库 geom/ 的强能力（DualQuat、TriangleMatcher、
// GridMap …）时，在调用点用本文件的转换函数把公开类型的值喂进去，算完再转回来。
//
// 为什么不做隐式转换：两套几何类型（jpov 与 geom）布局相同但类型不同，隐式转换会让
// 「这里到底在哪个坐标系 / 哪套类型里」在阅读时消失；显式 ToGeom / ToJpov 让边界
// 一目了然，也便于将来把 geom 彻底替换掉时只动这一个文件。
//
// 注意：本文件里的 `geom::` **不能**被全局替换成 `jpov::`（它就是用来给两套类型
// 做映射的桥，桥的两端必须各归各的命名空间）。

#ifndef JPOV_SRC_GEOM_BRIDGE_H_
#define JPOV_SRC_GEOM_BRIDGE_H_

#include "geom/common/quaternion.h"
#include "geom/common/vec.h"
#include "tools/jpov/interface/geom.h"

namespace jpov {
namespace geom_bridge {

inline geom::Vec3<float> ToGeom(const Vec3f& v) {
  return geom::Vec3<float>(v.x(), v.y(), v.z());
}

inline Vec3f ToJpov(const geom::Vec3<float>& v) {
  return Vec3f(v.x(), v.y(), v.z());
}

inline geom::Vec2<float> ToGeom(const Vec2f& v) {
  return geom::Vec2<float>(v.x(), v.y());
}

inline Vec2f ToJpov(const geom::Vec2<float>& v) {
  return Vec2f(v.x(), v.y());
}

inline geom::Vec3<double> ToGeom(const Vec3<double>& v) {
  return geom::Vec3<double>(v.x(), v.y(), v.z());
}

inline Vec3<double> ToJpov(const geom::Vec3<double>& v) {
  return Vec3<double>(v.x(), v.y(), v.z());
}

inline geom::Vec2<double> ToGeom(const Vec2<double>& v) {
  return geom::Vec2<double>(v.x(), v.y());
}

inline Vec2<double> ToJpov(const geom::Vec2<double>& v) {
  return Vec2<double>(v.x(), v.y());
}

inline geom::Quaternion<float> ToGeom(const Quaternion<float>& q) {
  return geom::Quaternion<float>(q.x, q.y, q.z, q.w);
}

inline Quaternion<float> ToJpov(const geom::Quaternion<float>& q) {
  return Quaternion<float>(q.x, q.y, q.z, q.w);
}

inline geom::Quaternion<double> ToGeom(const Quaternion<double>& q) {
  return geom::Quaternion<double>(q.x, q.y, q.z, q.w);
}

inline Quaternion<double> ToJpov(const geom::Quaternion<double>& q) {
  return Quaternion<double>(q.x, q.y, q.z, q.w);
}

}  // namespace geom_bridge
}  // namespace jpov

#endif  // JPOV_SRC_GEOM_BRIDGE_H_
