// Saves the enrolled-face database in the "facedb" flash partition so
// enrollments survive power-off.
#pragma once

#include "esp_err.h"
#include "face_db.h"

// ESP_OK if a valid saved database was loaded; ESP_ERR_NOT_FOUND if the
// partition is empty or holds no valid database (db is then left untouched).
esp_err_t face_store_load(face_db_t *db);

esp_err_t face_store_save(const face_db_t *db);
