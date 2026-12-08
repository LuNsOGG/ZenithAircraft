"use strict";

// Perfil de banco del BZ-251 con la cerámica arriba, capturado el 2026-12-07.
// La matriz corrige el campo en los ejes nativos del QMC5883L antes de alinear la proa.
window.SixPackMagneticCalibration = {
  model: 1,
  offsetLsb: [121.117881, 338.52145, 38.012696],
  inverseSoftIron: [
    [1.091503, -0.00833351, -0.008699792],
    [-0.00833351, 1.025984012, 0.014560166],
    [-0.008699792, 0.014560166, 0.893294557]
  ],
  bodyYawRotationDeg: 79.271055
};
