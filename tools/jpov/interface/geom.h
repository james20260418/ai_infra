// jpov/interface/geom.h — JPOV 对外几何类型（轻量、自洽、无第三方依赖）
//
// 为什么需要这个文件（而不是把仓库 geom/ 那套直接发给用户）：
//
//   1. **接口必须自洽**：RenderCommandList / MeshData / SkeletonType 等公开类型
//      里到处是向量、四元数、矩阵。如果这些类型来自仓库内另一个大库（geom/），
//      用户的 dist 里就必须再带上那 16 个头，其中还牵着 protobuf（生成的 .pb.h）
//      和 glog。打包面会从一个 SDK 变成「半个仓库」。
//   2. **信息传递只需要一小块**：公开接口真正用到的几何能力是 Vec / Quaternion /
//      Mat4 / PiecewiseLinearFunction + 几个标量小工具，约 1.2k 行，且全是
//      header-only、无 I/O、无外部状态。geom/ 里其余的东西（TriangleMatcher3d /
//      GridMap / Polyline2d / DualQuat …）是后端算法，不属于接口。
//   3. **命名空间属于 JPOV**：用户读到的类型名是 jpov::Vec3f，而不是某个内部库的
//      jpov::Vec3<float>。两边的几何类型因此是**不同类型**，谁也不会误以为可以
//      互传，也不会与用户工程里的同名类型 ODR 冲突。
//
// 与仓库 geom/ 的关系（重要）：
//   · 本文件是**对外信息传递**用的几何类型，不是通用数学库。新增能力前先问：
//     它出现在公开 API 的签名/字段里吗？只出现在后端实现里 → 留在后端用 geom/。
//   · 后端允许继续 include 仓库 geom/ 并使用其强能力；当公开类型的向量要喂给
//     geom/ 的算法时，在调用点做显式转换（见 src/geom_bridge.h），不做隐式转换
//     ——隐式转换会让「两套几何类型」在阅读时消失。
//   · 与 protobuf 无关：这里的 Vec 不提供 ToProto/FromProto。序列化属于具体业务
//     （如植被工具的 shape.proto），由那边自己 include geom/ 的转换函数。
//
// 本文件的 Vec / Quaternion / Mat4 / PiecewiseLinearFunction 实现逐字取自
// geom/common/{vec,quaternion}.h 与 geom/math/{mat4,piecewise_linear_function}.h，
// 只做了三件事：换命名空间、把 glog 断言换成本仓的 JPOV_* 宏、把标量工具内联进来。

#ifndef JPOV_INTERFACE_GEOM_H_
#define JPOV_INTERFACE_GEOM_H_

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstddef>
#include <iomanip>
#include <limits>
#include <ostream>
#include <random>
#include <sstream>
#include <string>
#include <type_traits>
#include <vector>

#include "tools/jpov/interface/log.h"

namespace jpov {

// ==================== 标量工具（原 geom/common/{common,math_util}.h 的最小交集） ====================

constexpr double kEpsilon = 1e-9;
constexpr double kInf = std::numeric_limits<double>::infinity();
constexpr double kTwoPi = 2.0 * M_PI;
constexpr double kSquareAngleHalfPi = 2.0;
constexpr double kSquareAnglePi = 4.0;
constexpr double kSquareAngleTwoPi = 8.0;

template <typename T>
constexpr T Sqr(T x) {
  return x * x;
}

template <typename T>
constexpr T Cube(T x) {
  return x * x * x;
}

template <typename T, typename R>
constexpr T Lerp(const T& start, const T& end, R ratio) {
  return start + (end - start) * ratio;
}

// 归一化角度到 [0, 2*pi)。
template <typename T>
T WrapAngle(T angle) {
  T residue = std::fmod(angle, kTwoPi);
  if (residue < 0.0) {
    residue += kTwoPi;
  }
  return residue;
}

// 归一化角度到 [-pi, pi)。
template <typename T>
T NormalizeAngle(T angle) {
  T result = WrapAngle<T>(angle);
  if (result >= M_PI) {
    result -= kTwoPi;
  }
  return result;
}

// 归一化 square angle 到 [0, 8)。
template <typename T>
T WrapSquareAngle(T angle) {
  T residue = std::fmod(angle, kSquareAngleTwoPi);
  if (residue < 0.0) {
    residue += kSquareAngleTwoPi;
  }
  return residue;
}

// 归一化 square angle 到 [-4, 4)。
template <typename T>
T NormalizeSquareAngle(T angle) {
  T result = WrapSquareAngle<T>(angle);
  if (result >= kSquareAnglePi) {
    result -= kSquareAngleTwoPi;
  }
  return result;
}

template <typename T>
constexpr bool ValueNear(T a, T b, T epsilon = kEpsilon) {
  return (a > b ? (a - b) : (b - a)) < epsilon;
}

// 调试字符串用的数值格式化（与仓库 geom 的 ToString 输出一致：科学计数、
// 保留 double 有效位）。内联在这里而不是引入 geom/common/common.cpp，
// 是为了让本头文件保持 header-only、可单独拷走。
inline std::string ToString(double x) {
  std::ostringstream buffer;
  buffer << std::scientific << std::setprecision(DBL_DIG);
  buffer << x;
  return buffer.str();
}

// 均匀分布随机数（Vec::RandomInBox / RandomUnit 用）。
// 只依赖调用方传入的 std::mt19937 —— 没有全局状态。
inline double RandomDouble(double min_v, double max_v, std::mt19937* seed) {
  return std::uniform_real_distribution<>(min_v, max_v)(*seed);
}

// ==================== Vec ====================


// Overriding is only resolved at runtime for virtual functions, because that's how dynamic binding is achieved.
// Non-virtual function calls are resolved at compile time.

// For a non-virtual function, by redeclaring it in child class, you are not overriding it, you are hiding it.

template <typename T, int Dim>
struct Vec;

  // General n-dimensional vector class.
  // It be slow but we allow it to happen, what we need for now is the basic functionality.
  template <typename T, int Dim>
  struct VecBase {
    static_assert(Dim > 0);
    using reference = T&;
    using const_reference = const T&;
    // General constructor.
    explicit VecBase(const std::vector<T>& list) {
      JPOV_CHECK_EQ(list.size(), Dim);
      size_t i = 0;
      for (const T value : list) {
        m[i] = value;
        ++i;
      }
    }

    VecBase() = default;


    Vec<T, Dim> MakeCopy() const {
      Vec<T, Dim> result;
      for (int i = 0; i < Dim; ++i) {
        result.m[i] = m[i];
      }
      return result;
    }


    // Debug string
    std::string DebugString() const {
      std::string res = "{";
      for (int i = 0; i < Dim - 1; ++i) {
        res += ToString(m[i]);
        res += ",";
      }
      res += ToString(m[Dim - 1]);
      res += "}";
      return res;
    }


    // Generate random vec with multi-variate uniform distribution in a hyper box.
    static Vec<T, Dim> RandomInBox(const Vec<T, Dim>& lb, const Vec<T, Dim>& ub, std::mt19937* seed);


    // What you need for it:
    // + -, dot, norm, ... all those for n-dimensionals.


    // ====== Binary operators =====
    Vec<T, Dim> operator+(const Vec<T, Dim>& other) const;

    Vec<T, Dim> operator-(const Vec<T, Dim>& other) const;

    void operator+=(const Vec<T, Dim>& other);

    void operator-=(const Vec<T, Dim>& other);

    template<typename TScalar>
    void operator*=(TScalar scalar);

    template<typename TScalar>
    Vec<T, Dim> operator*(TScalar scalar) const;

    // ===== Unary operators =====
    Vec<T, Dim> operator-() const;

    constexpr reference operator[](size_t i);

    constexpr const_reference operator[](size_t i) const;

    void operator=(const Vec<T, Dim>& other);

    bool operator==(const Vec<T, Dim>& other) const;

    constexpr bool operator!=(const Vec<T, Dim>& other) const {
      return !((*this) == other);
    }

    // 2-Norm
    // TODO(huaiyuan): Maybe https://en.wikipedia.org/wiki/Methods_ofcomputing_square_roots#Babylonian_method.
    constexpr T Norm() const {
      return std::sqrt(Sqr());
    }

    void Normalize() {
      const T norm = Norm();
      JPOV_DCHECK_GT(norm, 0.0);
      this->operator*=(1.0 / norm);
    }

    Vec<T, Dim> Unit() const {
      Vec<T, Dim> result = MakeCopy();
      result.Normalize();
      return result;
    }

    T Sqr() const;


    T DistanceSquareTo(const Vec<T, Dim>& other)  const {
      return this->operator-(other).Sqr();
    }

    // Tells whether the Cartesian distance to other point is smaller equal to epsilon.
    bool IsNear(const Vec<T, Dim>& other, T epsilon = kEpsilon) const {
      return DistanceSquareTo(other) <= jpov::Sqr(epsilon);
    }

    // Tells whether the vec is finite for all its dimensions.
    bool IsFinite() const{
      for (int i = 0; i < Dim; ++i) {
        if (!std::isfinite(m[i])) {
          return false;
        }
      }
      return true;
    }

    // Use C style so as to be CUDA friendly.
    T m[Dim] = { 0 };
  };

  template <typename T, int Dim>
  Vec<T, Dim> VecBase<T, Dim>::RandomInBox(const Vec<T, Dim>& lb, const Vec<T, Dim>& ub, std::mt19937* seed) {
    Vec<T, Dim> result;
    for (int i = 0; i < Dim; ++i) {
      result.m[i] = RandomDouble(lb.m[i], ub.m[i], seed);
    }
    return result;
  }


  template <typename T, int Dim>
  Vec<T, Dim> VecBase<T, Dim>::operator+(const Vec<T, Dim>& other) const {
    Vec<T, Dim> result;
    for (int i = 0; i < Dim; ++i) {
      result.m[i] = other.m[i] + m[i];
    }
    return result;
  }

  template <typename T, int Dim>
  Vec<T, Dim> VecBase<T, Dim>::operator-(const Vec<T, Dim>& other) const {
    Vec<T, Dim> result;
    for (int i = 0; i < Dim; ++i) {
      result.m[i] = m[i] - other.m[i];
    }
    return result;
  }

  template <typename T, int Dim>
  void VecBase<T, Dim>::operator+=(const Vec<T, Dim>& other) {
    for (int i = 0; i < Dim; ++i) {
      m[i] += other.m[i];
    }
  }

  template <typename T, int Dim>
  void VecBase<T, Dim>::operator-=(const Vec<T, Dim>& other) {
    for (int i = 0; i < Dim; ++i) {
      m[i] -= other.m[i];
    }
  }

  template <typename T, int Dim>
  template<typename TScalar>
  void VecBase<T, Dim>::operator*=(TScalar scalar) {
    for (int i = 0; i < Dim; ++i) {
      m[i] *= scalar;
    }
  }

  template <typename T, int Dim>
  template<typename TScalar>
  Vec<T, Dim> VecBase<T, Dim>::operator*(TScalar scalar) const {
    Vec<T, Dim> result;
    for (int i = 0; i < Dim; ++i) {
      result.m[i] = m[i] * scalar;
    }
    return result;
  }

  // ===== Unary operators =====
  template <typename T, int Dim>
  Vec<T, Dim> VecBase<T, Dim>::operator-() const {
    Vec<T, Dim> result;
    for (int i = 0; i < Dim; ++i) {
      result.m[i] = -m[i];
    }
    return result;
  }

  template <typename T, int Dim>
  constexpr T& VecBase<T, Dim>::operator[](size_t i) {
    JPOV_DCHECK_LT(i, Dim);
    return m[i];
  }

  template <typename T, int Dim>
  constexpr typename VecBase<T, Dim>::const_reference VecBase<T, Dim>::operator[](size_t i) const {
    JPOV_DCHECK_LT(i, Dim);
    return m[i];
  }

  template <typename T, int Dim>
  void VecBase<T, Dim>::operator=(const Vec<T, Dim>& other) {
    for (int i = 0; i < Dim; ++i) {
      m[i] = other.m[i];
    }
  }

  template <typename T, int Dim>
  bool VecBase<T, Dim>::operator==(const Vec<T, Dim>& other) const {
    for (int i = 0; i < Dim; ++i) {
      if (m[i] != other.m[i]) {
        return false;
      }
    }
    return true;
  }

  template <typename T, int Dim>
  T VecBase<T, Dim>::Sqr() const {
    T sum = 0.0;
    for (int i = 0; i < Dim; ++i) {
      sum += jpov::Sqr(m[i]);
    }
    return sum;
  }




template <typename T, int Dim>
struct Vec : public VecBase<T, Dim> {

  Vec(const std::vector<T>& list) : VecBase<T, Dim>(list) {};

  Vec() = default;
};

// Binary operators with Vec on the right
template <typename T, int Dim, typename TScalar>
constexpr Vec<T, Dim> operator*(TScalar scalar, const Vec<T, Dim>& vec) {
  return vec * scalar;
}

template <typename T, int Dim>
std::ostream& operator<<(std::ostream& os, const Vec<T, Dim>& vec)
{
  os << vec.DebugString();
  return os;
}


// ==========================
// ======== 2d vec ==========
// ==========================
// Vec<T,2> is:
// 1, First of all a partial specialization of Vec<T, Dim>.
// 2, A child class of VecBase<T, 2>.
template <typename T>
struct Vec<T, 2> : public VecBase<T, 2> {
  // Syntax "typename" is used to let compiler
  // identify template class member as type.
  using typename VecBase<T, 2>::reference;
  using typename VecBase<T, 2>::const_reference;
  using VecBase<T, 2>::m;


  // 2d vector constructor.
  constexpr Vec(T x, T y) {
    m[0] = x;
    m[1] = y;
  }

  Vec() = default;

  Vec<T, 2> MakeCopy() const {
    return Vec<T, 2>(*this);
  }


  static Vec<T, 2> RandomUnit(std::mt19937* seed) {
    return Vec<T, 2>::UnitFromAngle(RandomDouble(-M_PI, M_PI, seed));
  }


  // Debug string
  std::string DebugString() const {
    return "{" + ToString(x()) + "," + ToString(y()) + "}";
  }

  // Coordinate names of the 2-dimensional space.
  constexpr reference x() {
    return m[0];
  }
  constexpr const_reference x() const {
    return m[0];
  }
  constexpr reference y() {
    return m[1];
  }
  constexpr const_reference y() const {
    return m[1];
  }

  // What you need for 2d:
  // angles, cross prods.

  // =====Angle related utils=====
  static Vec<T, 2> UnitFromAngle(T angle) {
    return Vec<T, 2>{std::cos(angle), std::sin(angle)};
  }

  // TODO(huaiyuan): Implement fast sin, cos, atan2
  static Vec<T, 2> FastUnitFromAngle(T angle, int order = 2) {
    return Vec<T, 2>{std::cos(angle), std::sin(angle)};
  }

  // Rotate the vec in place.
  constexpr void Rotate90();

  constexpr void Rotate180();

  constexpr void Rotate270();

  constexpr void RotateByUnit(const Vec<T, 2>& unit);

  void Rotate(T angle) {
    RotateByUnit(UnitFromAngle(angle));
  }

  constexpr Vec<T, 2> Rotated90() const {
    return Vec<T, 2>{-y(), x()};
  }

  constexpr Vec<T, 2> Rotated180() const {
    return Vec<T, 2>{-x(), -y()};
  }

  constexpr Vec<T, 2> Rotated270() const {
    return Vec<T, 2>{y(), -x()};
  }

  constexpr Vec<T, 2>  RotatedByUnit(const Vec<T, 2>& unit) const;

  constexpr Vec<T, 2>  RotatedByUnit(T x, T y) const;

  constexpr Vec<T, 2> Rotated(T angle) const {
    return RotatedByUnit(UnitFromAngle(angle));
  }

  constexpr T Angle() const {
    return std::atan2(y(), x());
  }

  // We define a special type of angle: SquareAngle.
  // Angle(x,y) is proportional to the arc length on the unit circle, clamped by ray(x,y) and x-axis.
  // SquareAngle(x,y) is proportional to the arc length on the unit square(centered at (0,0) with width=2.0),
  // clamped by ray(x,y) and x-axis.
  //
  // Each Vec2 has a square angle. Normalized to be in [-4,4).
  // Square angle can be used to do angular sorting.
  // https://www.researchgate.net/figure/Uniform-distribution-of-a-simplified-angle-on-a-unit-square-Angle_fig1_281105392
  T SquareAngle() const;

  // A square unit is always on the unit square with (0,0) as its center,
  // 2.0 as its width.
  static Vec<T, 2> SquareUnitFromSquareAngle(T angle);


  // Inner product
  constexpr T Dot(const Vec<T, 2>& other) const {
    return x() * other.x() + y() * other.y();
  }

  // Cross product
  constexpr T Cross(const Vec<T, 2>& other) const {
    return  x() * other.y() - y() * other.x();
  }

};

template <typename T>
constexpr void  Vec<T, 2>::Rotate90() {
  T old_x = x();
  x() = -y();
  y() = old_x;
}

template <typename T>
constexpr void  Vec<T, 2>::Rotate180() {
  x() = -x();
  y() = -y();
}

template <typename T>
constexpr void Vec<T, 2>::Rotate270() {
  T old_x = x();
  x() = y();
  y() = -old_x;
}

template <typename T>
constexpr void Vec<T, 2>::RotateByUnit(const Vec<T, 2>& unit) {
  T new_x = x() * unit.x() - y() * unit.y();
  T new_y = x() * unit.y() + y() * unit.x();
  x() = new_x;
  y() = new_y;
}

template <typename T>
constexpr Vec<T, 2>  Vec<T, 2>::RotatedByUnit(const Vec<T, 2>& unit) const {
  return Vec<T, 2> { x()* unit.x() - y() * unit.y(),
    x()* unit.y() + y() * unit.x()};
}

template <typename T>
constexpr Vec<T, 2>  Vec<T, 2>::RotatedByUnit(T x, T y) const {
  return Vec<T, 2> { this->x()* x - this->y() * y,
    this->x()* y + this->y() * x};
}

template <typename T>
T Vec<T, 2>::SquareAngle() const {
  // Get sign and abs of x.
  T abs_x = x();
  const bool x_ge_0 = abs_x >= 0;
  if (!x_ge_0) {
    abs_x = -abs_x;
  }

  // Get sign and abs of y.
  T abs_y = y();
  const bool y_ge_0 = abs_y >= 0;
  if (!y_ge_0) {
    abs_y = -abs_y;
  }

  const bool x_longer = abs_x > abs_y;
  if (x_longer) {
    const T dy_dx = (abs_x < kEpsilon) ? 1.0 : (abs_y / abs_x);
    return x_ge_0 ? (y_ge_0 ? (dy_dx) : (-dy_dx)) :
      (y_ge_0 ? (4.0 - dy_dx) : (-4.0 + dy_dx));
  }
  else {
    const T dx_dy = (abs_y < kEpsilon) ? 1.0 : (abs_x / abs_y);
    return x_ge_0 ? (y_ge_0 ? (2.0 - dx_dy) : (-2.0 + dx_dy)) :
      (y_ge_0 ? (2.0 + dx_dy) : (-2.0 - dx_dy));
  }
}

template <typename T>
Vec<T, 2> Vec<T, 2>::SquareUnitFromSquareAngle(T angle) {
  angle = jpov::NormalizeSquareAngle(angle);
  if (angle >= -1.0 && angle < 3.0) {
    if (angle < 1.0) {
      // [-1.0, 1.0)
      return { 1.0 , angle };
    }
    else {
      // [1.0, 3.0)
      return { 2.0 - angle, 1.0 };
    }
  }
  else {
    if (angle < 0.0) {
      if (angle >= -3.0) {
        // [-3.0, -1.0)
        return  { angle + 2.0, -1.0 };
      }
      else {
        // [-4.0, -3.0)
        return  { -1.0,  -4.0 - angle };
      }
    }
    else {
      // [3.0, 4.0)
      return  { -1.0,  4.0 - angle };
    }
  }
}

// ==========================
// ======== 3d vec ==========
// ==========================
// Vec<T,3> is:
// 1, First of all a partial specialization of Vec<T, Dim>.
// 2, A child class of VecBase<T, 3>.
template <typename T>
struct Vec<T, 3> : public VecBase<T, 3> {
  // Syntax "typename" is used to let compiler
  // identify template class member as type.
  using typename VecBase<T, 3>::reference;
  using typename VecBase<T, 3>::const_reference;
  using VecBase<T, 3>::m;


  // 3d vector constructor.
  constexpr Vec(T x, T y, T z) {
    m[0] = x;
    m[1] = y;
    m[2] = z;
  }

  Vec() = default;

  Vec<T, 3> MakeCopy() const {
    return Vec<T, 3>(*this);
  }

  static Vec<T, 3> RandomUnit(std::mt19937* seed);

  // Debug string
  std::string DebugString() const {
    return "{" + ToString(x()) + "," + ToString(y()) + "," + ToString(z()) + "}";
  }

  // Coordinate names of the 3-dimensional space.
  constexpr reference x() {
    return m[0];
  }
  constexpr const_reference x() const {
    return m[0];
  }
  constexpr reference y() {
    return m[1];
  }
  constexpr const_reference y() const {
    return m[1];
  }
  constexpr reference z() {
    return m[2];
  }
  constexpr const_reference z() const {
    return m[2];
  }

  // What you need for 3d:
  // angles, cross prods.
  // =====Angle related utils=====
  // theta is the angle between unit and the z-axis.
  // phi is the angle of unit's xy-projection.
  // (The right hand axis is used).
  // We assume:
  // theta \in [0, pi].
  // phi \in [-pi, pi].
  static Vec<T, 3> UnitFromAngle(T theta, T phi);

  // Rotate the vec around the direction of axis
  // by the given angle.
  // WARNING: axis must be unit vector to make result correct.
  Vec<T, 3> RotatedBy(const Vec<T, 3>& axis, T angle) const;

  // Rotate the vec in place.
  // See RotatedBy for more reference.
  void RotateBy(const Vec<T, 3>& axis, T angle) {
    *this = RotatedBy(axis, angle);
  }

  // WARNING:
  // When xy-projection is around zero, please don't call this function as behavior undefined.
  constexpr T Phi() const {
    return std::atan2(y(), x());
  }

  // WARNING:
  // When vex is around zero, please don't call this function as behavior undefined.
  constexpr T Theta() const {
    const T xy = std::hypot(x(), y());
    return std::atan2(xy, z());
  }


  // Inner product
  constexpr T Dot(const Vec<T, 3>& other) const {
    return x() * other.x() + y() * other.y() + z() * other.z();
  }

  // Cross product
  // x1 \cross x2 is defined as the following determinant:
  // | nx, ny, nz |
  // | x1, y1, z1 |
  // | x2, y2, z2 |
  // We use right hand axis.
  // For example: nx \cross ny = nz.
  constexpr Vec<T, 3> Cross(const Vec<T, 3>& other) const {
    const T res_x = y() * other.z() - z() * other.y();
    const T res_y = z() * other.x() - x() * other.z();
    const T res_z = x() * other.y() - y() * other.x();
    return  Vec<T, 3>(res_x, res_y, res_z);
  }
};

template <typename T>
Vec<T, 3> Vec<T, 3>::RandomUnit(std::mt19937* seed) {
  constexpr int kMaxIter = 20;  // 0.5^20 ~ 0.000001.
  for (int i = 0; i < kMaxIter; ++i) {
    Vec<T, 3> pt_in_box(RandomDouble(-1.0, 1.0, seed),
      RandomDouble(-1.0, 1.0, seed),
      RandomDouble(-1.0, 1.0, seed));

    const T pt_sqr = pt_in_box.Sqr();
    if (pt_sqr > kEpsilon && pt_sqr <= 1.0) {
      return pt_in_box.Unit();
    }
  }
  return  Vec<T, 3>(1.0, 0.0, 0.0);
}

template <typename T>
Vec<T, 3> Vec<T, 3>::UnitFromAngle(T theta, T phi) {
  const T xy_unit_length = std::sin(theta);
  return Vec<T, 3>(
    /*x=*/xy_unit_length * std::cos(phi),
    /*y=*/xy_unit_length * std::sin(phi),
    /*z=*/std::cos(theta)
  );
}

template <typename T>
Vec<T, 3> Vec<T, 3>::RotatedBy(const Vec<T, 3>& axis, T angle) const {
  const Vec<T, 3> parallel_part = this->Dot(axis) * axis;

  // Compute the rotation in u-v plane.
  const Vec<T, 3> u = *this - parallel_part;
  const Vec<T, 3> v = axis.Cross(u);

  return std::cos(angle) * u + std::sin(angle) * v + parallel_part;
}

template <typename T>
using Vec1 = Vec<T, 1>;

template <typename T>
using Vec2 = Vec<T, 2>;

template <typename T>
using Vec3 = Vec<T, 3>;

template <typename T>
using Vec4 = Vec<T, 4>;

using Vec1d = Vec<double, 1>;
using Vec2d = Vec<double, 2>;
using Vec3d = Vec<double, 3>;
using Vec4d = Vec<double, 4>;



// ==================== Quaternion ====================



  // 四元数 rotation 类型（模板化）。字段 x,y,z,w（Hamilton），T 通常 float。
  template <typename T>
  struct Quaternion {
      static_assert(std::is_floating_point<T>::value,
                    "Quaternion scalar must be floating point");

      T x{0}, y{0}, z{0}, w{1};  // 默认为单位元（identity rotation）

      constexpr Quaternion() = default;

      // 从 (x,y,z,w) Hamilton 分量直接构造。调用方需自行归一化（见 Normalized）。
      constexpr Quaternion(T x_, T y_, T z_, T w_) : x(x_), y(y_), z(z_), w(w_) {}

      // ---- 工具 ----
      static Quaternion Identity() { return Quaternion(T{0}, T{0}, T{0}, T{1}); }

      // 范数平方 |q|^2 = x²+y²+z²+w²。
      T NormSqr() const { return x * x + y * y + z * z + w * w; }
      T Norm() const { return std::sqrt(NormSqr()); }

      // 归一化（若近零范数则不除，保持原值，避免 NaN——调用方应避免给零四元数）。
      void NormalizeInPlace() {
          const T n = Norm();
          const T kEps = static_cast<T>(1e-8);
          if (n > kEps) {
              const T inv = T{1} / n;
              x *= inv; y *= inv; z *= inv; w *= inv;
          }
      }
      Quaternion Normalized() const {
          Quaternion r = *this;
          r.NormalizeInPlace();
          return r;
      }

      // 共轭 q* = (-x,-y,-z,w)。用于逆（单位四元数 q^-1 = q*）。
      Quaternion Conjugate() const { return Quaternion(-x, -y, -z, w); }

      // ---- 运算 ----
      // Hamilton 乘法：先 b、后 a（组合旋转 a 再 b“结果 = a*b”？文档：
      //   人们常说 q1*q2 “先应用 q2、后 q1”。本实现严格按 Hamilton，
      //   组合顺序由调用方厘清（骨架根往子链通常 local 乘用 parent 在前）。
      Quaternion operator*(const Quaternion& o) const {
          return Quaternion(
              w * o.x + x * o.w + y * o.z - z * o.y,
              w * o.y - x * o.z + y * o.w + z * o.x,
              w * o.z + x * o.y - y * o.x + z * o.w,
              w * o.w - x * o.x - y * o.y - z * o.z);
      }
      Quaternion& operator*=(const Quaternion& o) {
          *this = *this * o;  // 见 operator* 顺序语义
          return *this;
      }

      // 两个四元数点积（求角度/cos 用，非旋转）。
      T Dot(const Quaternion& o) const {
          return x * o.x + y * o.y + z * o.z + w * o.w;
      }

      // 绕单位方向轴 axis 旋转 angle(rad) 的四元数（用于极轴表达/构造）。
      // Pre: axis 已归一化（视长度，内部不再归一：调用方保证，避免歧义）。
      static Quaternion FromAxisAngle(const jpov::Vec3<T>& axis, T angle) {
          const T s = std::sin(angle * T{0.5});
          const T c = std::cos(angle * T{0.5});
          // Vec3 访问是方法 x()/y()/z()（见 vec.h）。
          return Quaternion(axis.x() * s, axis.y() * s, axis.z() * s, c);
      }
  };

  // 用四元数 q 旋转向量 v（单位/归一化的 q 才正确；内部乘左=旋转约定）。
  template <typename T>
  jpov::Vec3<T> RotateVector(const Quaternion<T>& q, const jpov::Vec3<T>& v) {
      // 标准公式：v' = v + 2*w*(q_xyz × v) + 2*(q_xyz × (q_xyz × v))
      // (适用于近似单位 q；要更稳可先用 q 归一。)
      const T qx{q.x}, qy{q.y}, qz{q.z}, qw{q.w};
      const T vx{v.x()}, vy{v.y()}, vz{v.z()};
      const T two{2};
      // cross(q_xyz, v)
      const T cx0 = qy * vz - qz * vy;
      const T cy0 = qz * vx - qx * vz;
      const T cz0 = qx * vy - qy * vx;
      // cross(q_xyz, (q_xyz × v))
      const T dx = qy * cz0 - qz * cy0;
      const T dy = qz * cx0 - qx * cz0;
      const T dz = qx * cy0 - qy * cx0;
      // v' = v + 2*qw*(r×v) + 2*(q_xyz×(q_xyz×v))
      return jpov::Vec3<T>(
          vx + two * qw * cx0 + two * dx,
          vy + two * qw * cy0 + two * dy,
          vz + two * qw * cz0 + two * dz);
  }

  // 两个单位四元数之间的球面线性插值（动画帧间姿态过渡需要）。
  // a、b 需为单位四元数。t∈[0,1]。若 a、b 朝向相反(dot<0)会翻转：先取最短路径符号。
  template <typename T>
  Quaternion<T> Slerp(const Quaternion<T>& a, const Quaternion<T>& b, T t) {
      T dot = a.Dot(b);
      Quaternion<T> b2 = b;
      // 取最短（若 dot 为负翻转 b，避免绕远路/不自然翻转）。
      if (dot < T{0}) {
          b2 = Quaternion<T>(-b.x, -b.y, -b.z, -b.w);
          dot = -dot;
      }
      const T kAlign = static_cast<T>(1 - 1e-4);
      if (dot > kAlign) {
          // 几乎平行 → 线性插值 + 归一更快更稳。
          Quaternion<T> r(
              a.x + t * (b2.x - a.x),
              a.y + t * (b2.y - a.y),
              a.z + t * (b2.z - a.z),
              a.w + t * (b2.w - a.w));
          r.NormalizeInPlace();
          return r;
      }
      // 真球面。
      dot = std::max(T{-1}, std::min(T{1}, dot));
      const T theta = std::acos(dot);
      const T sinTheta = std::sin(theta);
      if (sinTheta < static_cast<T>(1e-8)) return a;  // 防御（几乎同向）
      const T o = std::sin((T{1} - t) * theta) / sinTheta;
      const T i = std::sin(t * theta) / sinTheta;
      return Quaternion<T>(
          o * a.x + i * b2.x,
          o * a.y + i * b2.y,
          o * a.z + i * b2.z,
          o * a.w + i * b2.w);
  }






// ==================== Mat4（jpov::math） ====================


  namespace math {

  // ==================== 基础构造 ====================

  // 4x4 矩阵，列主序：m[col * 4 + row]。
  struct Mat4 {
      float m[16];
  };

  // 单位矩阵。
  inline Mat4 Mat4Identity() {
      Mat4 r{};
      r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1.0f;
      return r;
  }

  // 平移矩阵（列主序，平移落在第 3 列 m[12..14]）。
  inline Mat4 Mat4Translation(float x, float y, float z) {
      Mat4 r = Mat4Identity();
      r.m[12] = x;
      r.m[13] = y;
      r.m[14] = z;
      return r;
  }

  inline Mat4 Mat4Translation(const Vec3<float>& t) {
      return Mat4Translation(t.x(), t.y(), t.z());
  }

  // 由四元数构造旋转矩阵（列主序）。pre: 传入四元数须已单位化（调用方保证）。
  inline Mat4 Mat4Rotation(const Quaternion<float>& q) {
      const float x = q.x, y = q.y, z = q.z, w = q.w;
      Mat4 r = Mat4Identity();
      // col0
      r.m[0] = 1.0f - 2.0f * (y * y + z * z);
      r.m[1] = 2.0f * (x * y + z * w);
      r.m[2] = 2.0f * (x * z - y * w);
      // col1
      r.m[4] = 2.0f * (x * y - z * w);
      r.m[5] = 1.0f - 2.0f * (x * x + z * z);
      r.m[6] = 2.0f * (y * z + x * w);
      // col2
      r.m[8]  = 2.0f * (x * z + y * w);
      r.m[9]  = 2.0f * (y * z - x * w);
      r.m[10] = 1.0f - 2.0f * (x * x + y * y);
      return r;
  }

  // 从**纯旋转**矩阵（左上 3×3 正交、无缩放）反解四元数 —— Mat4Rotation 的逆。
  //
  // 用途：对偶四元数蒙皮（DQS）需要把「已算好的刚体矩阵」重新表达成旋转四元数 + 平移
  //   （见 dual_quat.h 的 DualQuatFromRigidMatrix）；骨架烘焙链路是一路矩阵乘出来的，
  //   故必须有这道矩阵 → 四元数的逆运算。
  //
  // 实现：Shepperd 法（按 trace 与 3×3 对角元挑最大分支，避免除以近零量，数值最稳）。
  // Pre: 左上 3×3 是正交旋转矩阵（调用方保证；本函数**不做**正交性校验，非正交输入
  //   会得到无意义四元数）。返回值为**单位**四元数。
  // 说明：q 与 −q 表示同一旋转；本函数固定返回 w ≥ 0 那一支，使**同一姿态的烘焙结果唯一**
  //   （便于测试与逐字节复现）。真正的抗对偶（antipodality）修正在混合处做 —— 见
  //   dual_quat.h 文件头（逐顶点按权重最大骨统一符号）。
  inline Quaternion<float> Mat4ToQuaternion(const Mat4& m) {
      // 列主序：R[row][col] = m.m[col * 4 + row]（下同，逐项摊开避免下标绕晕）。
      const float r00 = m.m[0],  r01 = m.m[4],  r02 = m.m[8];
      const float r10 = m.m[1],  r11 = m.m[5],  r12 = m.m[9];
      const float r20 = m.m[2],  r21 = m.m[6],  r22 = m.m[10];

      Quaternion<float> q;
      const float trace = r00 + r11 + r22;
      if (trace > 0.0f) {
          const float s = std::sqrt(trace + 1.0f) * 2.0f;  // 4w
          q.w = 0.25f * s;
          q.x = (r21 - r12) / s;
          q.y = (r02 - r20) / s;
          q.z = (r10 - r01) / s;
      } else if (r00 > r11 && r00 > r22) {
          const float s = std::sqrt(1.0f + r00 - r11 - r22) * 2.0f;  // 4x
          q.w = (r21 - r12) / s;
          q.x = 0.25f * s;
          q.y = (r01 + r10) / s;
          q.z = (r02 + r20) / s;
      } else if (r11 > r22) {
          const float s = std::sqrt(1.0f + r11 - r00 - r22) * 2.0f;  // 4y
          q.w = (r02 - r20) / s;
          q.x = (r01 + r10) / s;
          q.y = 0.25f * s;
          q.z = (r12 + r21) / s;
      } else {
          const float s = std::sqrt(1.0f + r22 - r00 - r11) * 2.0f;  // 4z
          q.w = (r10 - r01) / s;
          q.x = (r02 + r20) / s;
          q.y = (r12 + r21) / s;
          q.z = 0.25f * s;
      }
      q.NormalizeInPlace();
      // 符号归一（w ≥ 0）：让同一旋转矩阵每次都反解出**同一个**四元数（见上方说明）。
      if (q.w < 0.0f) {
          q.x = -q.x;
          q.y = -q.y;
          q.z = -q.z;
          q.w = -q.w;
      }
      return q;
  }

  // 由轴 + 角（弧度）构造旋转矩阵。内部归一化轴（零轴则返回单位阵）。
  inline Mat4 Mat4RotationAxisAngle(const Vec3<float>& axis, float radians) {
      const float len = axis.Norm();
      if (len <= 1e-8f) {
          return Mat4Identity();
      }
      return Mat4Rotation(Quaternion<float>::FromAxisAngle(axis.Unit(), radians));
  }

  // ==================== 运算 ====================

  // c = a × b。语义：对点先作用 b，再作用 a（列主序下的标准结合）。
  inline Mat4 Mat4Mul(const Mat4& a, const Mat4& b) {
      Mat4 c{};
      for (int col = 0; col < 4; ++col) {
          for (int row = 0; row < 4; ++row) {
              float sum = 0.0f;
              for (int k = 0; k < 4; ++k) {
                  sum += a.m[k * 4 + row] * b.m[col * 4 + k];
              }
              c.m[col * 4 + row] = sum;
          }
      }
      return c;
  }

  // 把点（w=1）喂给矩阵：p' = M · (x,y,z,1)。返回齐次化后的 xyz。
  // ⚠️ 仿射矩阵 w' 恒为 1，这里不做除法；透视矩阵不适用（本工程不用）。
  inline Vec3<float> Mat4TransformPoint(const Mat4& m, const Vec3<float>& p) {
      const float x = p.x(), y = p.y(), z = p.z();
      return Vec3<float>(m.m[0] * x + m.m[4] * y + m.m[8]  * z + m.m[12],
                         m.m[1] * x + m.m[5] * y + m.m[9]  * z + m.m[13],
                         m.m[2] * x + m.m[6] * y + m.m[10] * z + m.m[14]);
  }

  // 把方向（w=0）喂给矩阵：忽略平移分量。
  inline Vec3<float> Mat4TransformVector(const Mat4& m, const Vec3<float>& v) {
      const float x = v.x(), y = v.y(), z = v.z();
      return Vec3<float>(m.m[0] * x + m.m[4] * y + m.m[8]  * z,
                         m.m[1] * x + m.m[5] * y + m.m[9]  * z,
                         m.m[2] * x + m.m[6] * y + m.m[10] * z);
  }

  // 提取平移分量（第 3 列）。
  inline Vec3<float> Mat4TranslationOf(const Mat4& m) {
      return Vec3<float>(m.m[12], m.m[13], m.m[14]);
  }

  // 求逆（**仅仿射**：末行须为 [0,0,0,1]）。
  // 仿射矩阵 A = [R|t]，其逆 = [R⁻¹ | -R⁻¹t]；这里对左上 3x3 做通用伴随/行列式求逆，
  // 以同时容纳含缩放的仿射（骨架 rest 平移不影响 3x3，但保险起见按通用式写）。
  // 非仿射（末行不是 [0,0,0,1]）→ JPOV_LOG_FATAL()：本工程不产生，静默给错值会埋雷。
  inline Mat4 Mat4InverseAffine(const Mat4& m) {
      const float kEpsRow = 1e-5f;
      JPOV_CHECK(std::fabs(m.m[3]) < kEpsRow && std::fabs(m.m[7]) < kEpsRow &&
            std::fabs(m.m[11]) < kEpsRow && std::fabs(m.m[15] - 1.0f) < kEpsRow)
          << "Mat4InverseAffine: 只支持仿射矩阵（末行须为 [0,0,0,1]）";

      // 左上 3x3（列主序取法：a[col][row] = m[col*4+row]）。
      const float a00 = m.m[0], a10 = m.m[1], a20 = m.m[2];   // col0
      const float a01 = m.m[4], a11 = m.m[5], a21 = m.m[6];   // col1
      const float a02 = m.m[8], a12 = m.m[9], a22 = m.m[10];  // col2

      const float det = a00 * (a11 * a22 - a12 * a21) -
                        a01 * (a10 * a22 - a12 * a20) +
                        a02 * (a10 * a21 - a11 * a20);
      JPOV_CHECK(std::fabs(det) > 1e-12f)
          << "Mat4InverseAffine: 3x3 部分奇异（det≈0），不可逆";

      const float inv_det = 1.0f / det;
      // 3x3 逆（列主序结果，转置后写回）。
      Mat4 r{};
      r.m[0] = (a11 * a22 - a12 * a21) * inv_det;
      r.m[1] = (a12 * a20 - a10 * a22) * inv_det;
      r.m[2] = (a10 * a21 - a11 * a20) * inv_det;

      r.m[4] = (a02 * a21 - a01 * a22) * inv_det;
      r.m[5] = (a00 * a22 - a02 * a20) * inv_det;
      r.m[6] = (a01 * a20 - a00 * a21) * inv_det;

      r.m[8]  = (a01 * a12 - a02 * a11) * inv_det;
      r.m[9]  = (a02 * a10 - a00 * a12) * inv_det;
      r.m[10] = (a00 * a11 - a01 * a10) * inv_det;

      // 平移列 = -R⁻¹ · t
      const float tx = m.m[12], ty = m.m[13], tz = m.m[14];
      r.m[12] = -(r.m[0] * tx + r.m[4] * ty + r.m[8]  * tz);
      r.m[13] = -(r.m[1] * tx + r.m[5] * ty + r.m[9]  * tz);
      r.m[14] = -(r.m[2] * tx + r.m[6] * ty + r.m[10] * tz);
      r.m[15] = 1.0f;
      return r;
  }

  // ==================== 骨架常用组合 ====================

  // 关节的局部 rest 变换：local = T(rest_offset) × R(bind_rotation)。
  // 语义（骨架约定）：**先平移骨长、再按 bind 朝向旋转**；旋转不改变自身位置，只决定朝向。
  // 这是「pose 全恒等时 = T-pose」的构造式（identity pose 下 jointLocal 即此式）。
  inline Mat4 JointLocalRest(const Vec3<float>& rest_offset,
                             const Quaternion<float>& bind_rotation) {
      return Mat4Mul(Mat4Translation(rest_offset), Mat4Rotation(bind_rotation));
  }

  // 关节的局部变换：local = T(rest_offset) × R(bind_rotation) × R(pose_rotation)。
  // pose_rotation 为恒等时退化为 JointLocalRest（= T-pose）。
  inline Mat4 JointLocal(const Vec3<float>& rest_offset,
                         const Quaternion<float>& bind_rotation,
                         const Quaternion<float>& pose_rotation) {
      return Mat4Mul(JointLocalRest(rest_offset, bind_rotation),
                     Mat4Rotation(pose_rotation));
  }

  }  // namespace math


// ==================== PiecewiseLinearFunction（jpov::math） ====================


  namespace math {

  template <typename T>
  class PiecewiseLinearFunction {
   public:
    // 构造：x 与 y 长度一致且至少为 1；x 必须严格递增。
    // Pre-condition: xs.size() == ys.size() 且 >= 1；xs 严格递增。
    PiecewiseLinearFunction(const std::vector<double>& xs,
                            const std::vector<T>& ys) {
      JPOV_CHECK_EQ(xs.size(), ys.size()) << "x 与 y 长度不一致";
      JPOV_CHECK_GE(xs.size(), static_cast<size_t>(1)) << "断点至少 1 个";
      for (size_t i = 1; i < xs.size(); ++i) {
        JPOV_CHECK_GT(xs[i], xs[i - 1]) << "x 必须严格递增，冲突于 [" << i - 1 << ", "
                                   << i << "]: " << xs[i - 1] << " -> " << xs[i];
      }
      xs_ = xs;
      ys_ = ys;
    }

    // 查询 x 处对应的 y。
    // x 落在断点区间内 -> 线性插值；落在两端之外 -> 返回对应端点 y。
    T operator()(double x) const {
      if (x <= xs_.front()) {
        return ys_.front();
      }
      if (x >= xs_.back()) {
        return ys_.back();
      }
      // 找第一个 x 不小于给定值的断点，二分 O(log n)。
      const size_t ub =
          static_cast<size_t>(std::lower_bound(xs_.begin(), xs_.end(), x) -
                              xs_.begin());
      // lower_bound 返回 [1, n-1]（已由上方越界提前 return 保证 ub >= 1），
      // 但为防御未来改动破坏不变量，访问前仍 clamp 一下。
      JPOV_CHECK_GE(ub, static_cast<size_t>(1));
      JPOV_CHECK_LT(ub, xs_.size());
      const size_t idx = ub;
      const double x0 = xs_[idx - 1];
      const double x1 = xs_[idx];
      const T y0 = ys_[idx - 1];
      const T y1 = ys_[idx];
      const double t = (x - x0) / (x1 - x0);
      return y0 + (y1 - y0) * t;
    }

    const std::vector<double>& xs() const { return xs_; }
    const std::vector<T>& ys() const { return ys_; }

   private:
    std::vector<double> xs_;
    std::vector<T> ys_;
  };

  }  // namespace math


// ==================== 常用别名 ====================
// Vec 的 double 别名已在上面给出（Vec2d …）；这里只补接口层最常用的 float 名。

using Vec1f = Vec<float, 1>;
using Vec2f = Vec<float, 2>;
using Vec3f = Vec<float, 3>;
using Vec4f = Vec<float, 4>;

using Quaternionf = Quaternion<float>;

}  // namespace jpov

#endif  // JPOV_INTERFACE_GEOM_H_
