# smartvisiond

SMARTVISIOND_VERSION = 1.0
SMARTVISIOND_SITE = $(BR2_EXTERNAL_SMARTVISION_PATH)/package/smartvisiond/src
SMARTVISIOND_SITE_METHOD = local
SMARTVISIOND_LICENSE = MIT
SMARTVISIOND_LICENSE_FILES = LICENSE
SMARTVISIOND_DEPENDENCIES = host-pkgconf libgpiod2 jpeg-turbo

define SMARTVISIOND_USERS
	smartvision -1 smartvision -1 * /var/lib/smartvision /sbin/nologin - Smart Vision Trigger daemon
endef

define SMARTVISIOND_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) $(TARGET_CONFIGURE_OPTS) -C $(@D)
endef

define SMARTVISIOND_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/build/smartvisiond $(TARGET_DIR)/usr/bin/smartvisiond
	$(INSTALL) -D -m 0644 $(SMARTVISIOND_PKGDIR)/99-smartvision.rules \
		$(TARGET_DIR)/usr/lib/udev/rules.d/99-smartvision.rules
endef

define SMARTVISIOND_INSTALL_INIT_SYSTEMD
	$(INSTALL) -D -m 0644 $(SMARTVISIOND_PKGDIR)/smartvisiond.service \
		$(TARGET_DIR)/usr/lib/systemd/system/smartvisiond.service
	$(INSTALL) -D -m 0644 $(SMARTVISIOND_PKGDIR)/50-smartvisiond.preset \
		$(TARGET_DIR)/usr/lib/systemd/system-preset/50-smartvisiond.preset
endef

$(eval $(generic-package))
