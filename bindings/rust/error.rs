// SPDX-License-Identifier: Apache-2.0
use crate::{qw_status, qw_status_str, QW_OK};
use core::error::Error;
use core::ffi::CStr;
use core::fmt;

/// Native error code. Display uses the codec's static error message.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct WebpError(pub qw_status);

pub(super) fn check(status: qw_status) -> Result<(), WebpError> {
    if status == QW_OK {
        Ok(())
    } else {
        Err(WebpError(status))
    }
}

impl fmt::Display for WebpError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        // SAFETY: The library returns static text for every status.
        let text = unsafe { CStr::from_ptr(qw_status_str(self.0)) };
        f.write_str(&text.to_string_lossy())
    }
}

impl Error for WebpError {}
