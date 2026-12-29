// CAM16-UCS forward / inverse (colour XYZ_to_CAM16UCS / CAM16UCS_to_XYZ; numpy reference tools/oracle/mini_port.py
// xyz_to_cam16ucs / cam16ucs_to_xyz), with colour's guards (research D.7): spow keeps the sign, sdiv gives 0 for
// x/0 and non-finite quotients, J' = max(J, EPSILON) in the inverse, a, b = 0 where t = 0.
// Both work on q = F_L * D_RGB * (M16 . XYZ) with XYZ on the Y = 1 scale: the caller folds the 3x3 matrices, the
// x100 of the Y = 100 domain and the F_L/100 of the post-adaptation compression into one matrix (in double, on the
// CPU), so q is exactly the argument of colour's spow(F_L |RGB_c| / 100, 0.42).
// The hue stays in radians: colour's degrees(atan2) % 360 only enters through cos/sin, which are 2 pi periodic.

// Viewing-condition constants (CIECAM02 "Average" surround, c = 0.69, N_c = 1), computed in double on the CPU.
struct Cam16 {
    float N_bb, A_w;
    float cz;    // c * z
    float t_k;   // (50000 / 13) N_c N_cb
    float c_k;   // (1.64 - 0.29^n)^0.73
    float F_L4;  // F_L^0.25
};

const float CAM16_C1 = 0.007, CAM16_C2 = 0.0228;   // CAM02-UCS coefficients (colour COEFFICIENTS_UCS_LUO2006)
const float CAM16_EPSILON = 2.220446049250313e-16;   // colour EPSILON = np.finfo(np.double).eps

float spow(float a, float p) { return sign(a) * pow(abs(a), p); }   // every p here is > 0, so pow(0, p) = 0
vec3 spow(vec3 a, float p) { return sign(a) * pow(abs(a), vec3(p)); }

float sdiv(float a, float b) {
    if (b == 0.0) return 0.0;
    float r = a / b;
    return isnan(r) || isinf(r) ? 0.0 : r;
}

float atan2_safe(float y, float x) { return x == 0.0 && y == 0.0 ? 0.0 : atan(y, x); }   // GLSL leaves (0, 0) undefined

// q -> J'a'b'
vec3 cam16ucs_from_q(vec3 q, Cam16 k) {
    vec3 fl = pow(abs(q), vec3(0.42));
    vec3 ra = 400.0 * sign(q) * fl / (27.13 + fl) + 0.1;
    float a = ra.x - 12.0 * ra.y / 11.0 + ra.z / 11.0;
    float b = (ra.x + ra.y - 2.0 * ra.z) / 9.0;
    float h = atan2_safe(b, a);
    float e_t = (cos(2.0 + h) + 3.8) / 4.0;
    float A = (2.0 * ra.x + ra.y + ra.z / 20.0 - 0.305) * k.N_bb;
    float J = 100.0 * spow(A / k.A_w, k.cz);
    float t = k.t_k * sdiv(e_t * sqrt(a * a + b * b), ra.x + ra.y + 21.0 * ra.z / 20.0);
    float M = spow(t, 0.9) * spow(J / 100.0, 0.5) * k.c_k * k.F_L4;
    float Jp = (1.0 + 100.0 * CAM16_C1) * J / (1.0 + CAM16_C1 * J);
    float Mp = log(1.0 + CAM16_C2 * M) / CAM16_C2;
    return vec3(Jp, Mp * cos(h), Mp * sin(h));
}

// J'a'b' -> q
vec3 cam16ucs_to_q(vec3 jab, Cam16 k) {
    float J = -jab.x / (CAM16_C1 * jab.x - 1.0 - 100.0 * CAM16_C1);
    float Mp = length(jab.yz);
    float h = atan2_safe(jab.z, jab.y);
    float C = (exp(Mp * CAM16_C2) - 1.0) / CAM16_C2 / k.F_L4;
    float t = spow(C / (sqrt(max(J, CAM16_EPSILON) / 100.0) * k.c_k), 1.0 / 0.9);
    float e_t = (cos(2.0 + h) + 3.8) / 4.0;
    float A = k.A_w * spow(J / 100.0, 1.0 / k.cz);
    float P1 = sdiv(k.t_k * e_t, t);
    float P2 = A / k.N_bb + 0.305;
    const float P3 = 21.0 / 20.0;
    float s = sin(h), co = cos(h);
    float cs = sdiv(co, s), sc = sdiv(s, co), P4 = sdiv(P1, s), P5 = sdiv(P1, co);
    float n = P2 * (2.0 + P3) * (460.0 / 1403.0);
    float a, b;
    if (abs(s) >= abs(co)) {
        b = n / (P4 + (2.0 + P3) * (220.0 / 1403.0) * cs - 27.0 / 1403.0 + P3 * (6300.0 / 1403.0));
        a = b * cs;
    } else {
        a = n / (P5 + (2.0 + P3) * (220.0 / 1403.0) - (27.0 / 1403.0 - P3 * (6300.0 / 1403.0)) * sc);
        b = a * sc;
    }
    if (t == 0.0) a = b = 0.0;
    vec3 ra = vec3(460.0 * P2 + 451.0 * a + 288.0 * b,
                   460.0 * P2 - 891.0 * a - 261.0 * b,
                   460.0 * P2 - 220.0 * a - 6300.0 * b) / 1403.0;
    vec3 u = ra - 0.1;
    return sign(u) * spow(27.13 * abs(u) / (400.0 - abs(u)), 1.0 / 0.42);
}
