#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

PRODUCT_SOONG_NAMESPACES += \
    hardware/lineage/wfd

PRODUCT_PACKAGES += \
    WfdCommon \
    WfdFrameworksResOverlay \
    libstagefright_wfd \
    libwfd_jni

PRODUCT_SYSTEM_EXT_PROPERTIES += \
    persist.debug.wfd.enable=1
